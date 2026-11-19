"""Regression tests for custom-type validation gaps.

Covers fixes for issues where validation was bypassed or the round-trip
broke:

1. Class-level defaults were never validated (msgspec applies struct
   defaults directly, bypassing ``dec_hook``).
2. ``model_dump_json`` failed for structs holding custom-typed values
   (no ``enc_hook`` on the output encoder).
3. kwargs with already-validated instances failed to encode (no
   ``enc_hook`` on the internal encoder).
4. ``ConStr`` as a field annotation raised ``NotImplementedError``.
5. ``schema()`` failed for custom types (no ``schema_hook``).
"""

# ==============================================================================
# Imports
# ==============================================================================

import datetime
from typing import Annotated

import msgspec
import pytest

from msgspec_ext import BaseSettings
from msgspec_ext.types import (
    ByteSize,
    ConStr,
    EmailStr,
    HttpUrl,
    PositiveInt,
    SecretStr,
)


@pytest.fixture(autouse=True)
def _clean_env(monkeypatch):
    """Remove relevant env vars so tests are deterministic."""
    for var in ("EMAIL", "KEY", "SIZE", "NOME", "URL", "N"):
        monkeypatch.delenv(var, raising=False)


# ==============================================================================
# Default Value Validation
# ==============================================================================


class TestDefaultValidation:
    """Class-level defaults must be validated like any other value."""

    def test_invalid_email_default_rejected(self):
        class AppSettings(BaseSettings):
            email: EmailStr = "not-an-email"

        with pytest.raises(ValueError, match="Invalid default value.*email"):
            AppSettings()

    def test_invalid_positive_int_default_rejected(self):
        class AppSettings(BaseSettings):
            n: PositiveInt = -10

        with pytest.raises(ValueError, match="Invalid default value.*'n'"):
            AppSettings()

    def test_invalid_bytesize_default_rejected(self):
        class AppSettings(BaseSettings):
            size: ByteSize = "16XB"  # unknown unit

        with pytest.raises(ValueError, match="Invalid default value.*size"):
            AppSettings()

    def test_invalid_default_in_annotated_rejected(self):
        class AppSettings(BaseSettings):
            email: Annotated[EmailStr, msgspec.Meta(description="x")] = "bad"

        with pytest.raises(ValueError, match="Invalid default value"):
            AppSettings()

    def test_invalid_default_in_union_rejected(self):
        class AppSettings(BaseSettings):
            email: EmailStr | None = "bad"

        with pytest.raises(ValueError, match="Invalid default value"):
            AppSettings()

    def test_valid_default_coerced_to_custom_type(self):
        """A valid default must become an instance of the custom type."""

        class AppSettings(BaseSettings):
            email: EmailStr = "ok@example.com"
            size: ByteSize = "16MB"

        s = AppSettings()
        assert isinstance(s.email, EmailStr)
        assert s.email == "ok@example.com"
        assert isinstance(s.size, ByteSize)
        assert s.size == 16_000_000

    def test_default_instance_kept_as_is(self):
        """A default that is already a validated instance is not re-created."""
        default = EmailStr("noreply@example.com")

        class AppSettings(BaseSettings):
            email: EmailStr = default

        s = AppSettings()
        assert s.email is default

    def test_none_default_in_optional_allowed(self):
        class AppSettings(BaseSettings):
            email: EmailStr | None = None

        s = AppSettings()
        assert s.email is None


# ==============================================================================
# Serialization (model_dump_json)
# ==============================================================================


class TestModelDumpJson:
    """model_dump_json must work for structs holding custom-typed values."""

    def test_dump_json_with_email_field(self):
        class AppSettings(BaseSettings):
            email: EmailStr

        s = AppSettings(email="ok@example.com")
        assert s.model_dump_json() == '{"email":"ok@example.com"}'

    def test_dump_json_masks_secret(self):
        class AppSettings(BaseSettings):
            key: SecretStr

        s = AppSettings(key="super-secret")
        dumped = s.model_dump_json()
        assert "super-secret" not in dumped
        assert "**********" in dumped

    def test_dump_json_with_bytesize(self):
        class AppSettings(BaseSettings):
            size: ByteSize

        s = AppSettings(size="1KB")
        assert s.model_dump_json() == '{"size":1000}'


# ==============================================================================
# kwargs with already-validated instances
# ==============================================================================


class TestKwargsWithInstances:
    """Passing custom-type instances as kwargs must round-trip."""

    def test_email_instance_round_trip(self):
        class AppSettings(BaseSettings):
            email: EmailStr

        s = AppSettings(email=EmailStr("ok@example.com"))
        assert isinstance(s.email, EmailStr)
        assert s.email == "ok@example.com"

    def test_secret_instance_preserves_real_value(self):
        class AppSettings(BaseSettings):
            key: SecretStr

        s = AppSettings(key=SecretStr("real-value"))
        # The real value must survive the round-trip (not be masked)
        assert s.key.get_secret_value() == "real-value"

    def test_bytesize_instance_round_trip(self):
        class AppSettings(BaseSettings):
            size: ByteSize

        s = AppSettings(size=ByteSize("2MB"))
        assert s.size == 2_000_000

    def test_url_instance_round_trip(self):
        class AppSettings(BaseSettings):
            url: HttpUrl

        s = AppSettings(url=HttpUrl("https://example.com/x"))
        assert isinstance(s.url, HttpUrl)
        assert s.url == "https://example.com/x"


# ==============================================================================
# ConStr as field annotation
# ==============================================================================


class TestConStrField:
    """Bare ConStr as a field annotation must decode (as unconstrained str)."""

    def test_constr_field_accepts_string(self):
        class AppSettings(BaseSettings):
            nome: ConStr

        s = AppSettings(nome="anything")
        assert isinstance(s.nome, ConStr)
        assert s.nome == "anything"

    def test_declarative_constraints_use_meta(self):
        """Documented replacement: Annotated[str, Meta(...)] for constraints."""

        class AppSettings(BaseSettings):
            code: Annotated[str, msgspec.Meta(min_length=3)]

        s = AppSettings(code="abc")
        assert s.code == "abc"

        with pytest.raises(ValueError, match="Validation error"):
            AppSettings(code="ab")


# ==============================================================================
# JSON Schema generation
# ==============================================================================


class TestSchema:
    """schema() must work for settings using custom types."""

    def test_schema_with_custom_types(self):
        class AppSettings(BaseSettings):
            email: EmailStr
            key: SecretStr
            size: ByteSize

        # The struct class (with schema support) is created on instantiation
        settings = AppSettings(email="a@b.com", key="x", size="1KB")
        schema = settings.schema()
        # msgspec inlines or $defs the struct; resolve properties either way
        props = self._resolve_properties(schema, "AppSettings")
        assert props["email"] == {"type": "string", "format": "email"}
        assert props["key"] == {"type": "string"}
        assert props["size"] == {"type": "integer", "minimum": 0}

    @staticmethod
    def _resolve_properties(schema: dict, title: str) -> dict:
        if "properties" in schema:
            return schema["properties"]
        for defn in schema.get("$defs", {}).values():
            if defn.get("title") == title and "properties" in defn:
                return defn["properties"]
        return schema.get("$defs", {}).get(title, {}).get("properties", {})


# ==============================================================================
# Env/kwargs validation still intact (guard against regressions)
# ==============================================================================


class TestExistingValidationIntact:
    """The fixed paths must not weaken existing validation."""

    def test_invalid_env_value_still_rejected(self, monkeypatch):
        class AppSettings(BaseSettings):
            email: EmailStr

        monkeypatch.setenv("EMAIL", "not-an-email")
        with pytest.raises(ValueError, match="Invalid email format"):
            AppSettings()

    def test_invalid_kwarg_string_still_rejected(self):
        class AppSettings(BaseSettings):
            email: EmailStr

        with pytest.raises(ValueError, match="Invalid email format"):
            AppSettings(email="not-an-email")

    def test_past_date_rejects_future(self, monkeypatch):
        from msgspec_ext.types import PastDate

        class AppSettings(BaseSettings):
            d: PastDate

        future = (
            datetime.date.today() + datetime.timedelta(days=30)  # noqa: DTZ011
        ).isoformat()
        monkeypatch.setenv("D", future)
        with pytest.raises(ValueError, match="Date must be in the past"):
            AppSettings()
