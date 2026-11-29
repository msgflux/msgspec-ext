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
    for var in ("EMAIL", "EMAILS", "KEY", "SIZE", "NOME", "URL", "N", "D"):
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
# Collection Default Validation
# ==============================================================================


class TestCollectionDefaultValidation:
    """Defaults for collections with validating element types must be
    validated element-by-element (msgspec applies struct defaults directly,
    bypassing ``dec_hook``)."""

    def test_list_invalid_element_rejected(self):
        class AppSettings(BaseSettings):
            emails: list[EmailStr] = ["a@b.com", "not-an-email"]

        with pytest.raises(ValueError, match="Invalid default value.*'emails'"):
            AppSettings()

    def test_list_valid_default_coerced_to_custom_type(self):
        class AppSettings(BaseSettings):
            emails: list[EmailStr] = ["a@b.com", "c@d.org"]

        s = AppSettings()
        assert isinstance(s.emails, list)
        assert all(isinstance(e, EmailStr) for e in s.emails)
        assert s.emails == ["a@b.com", "c@d.org"]

    def test_dict_invalid_constrained_value_rejected(self):
        class AppSettings(BaseSettings):
            limits: dict[str, PositiveInt] = {"a": 1, "b": -5}

        with pytest.raises(ValueError, match="Invalid default value.*'limits'"):
            AppSettings()

    def test_dict_valid_constrained_default(self):
        class AppSettings(BaseSettings):
            limits: dict[str, PositiveInt] = {"a": 1, "b": 2}

        s = AppSettings()
        assert s.limits == {"a": 1, "b": 2}

    def test_set_bytesize_default(self):
        class AppSettings(BaseSettings):
            sizes: set[ByteSize] = {"1KB", "2KB"}

        s = AppSettings()
        assert s.sizes == {1000, 2000}
        assert all(isinstance(x, ByteSize) for x in s.sizes)

    def test_tuple_variadic_email_default(self):
        class AppSettings(BaseSettings):
            emails: tuple[EmailStr, ...] = ("a@b.com",)

        s = AppSettings()
        assert isinstance(s.emails, tuple)
        assert isinstance(s.emails[0], EmailStr)

    def test_tuple_invalid_element_rejected(self):
        class AppSettings(BaseSettings):
            emails: tuple[EmailStr, ...] = ("a@b.com", "bad")

        with pytest.raises(ValueError, match="Invalid default value.*'emails'"):
            AppSettings()

    def test_nested_list_invalid_rejected(self):
        class AppSettings(BaseSettings):
            matrix: list[list[PositiveInt]] = [[1, 2], [3, -4]]

        with pytest.raises(ValueError, match="Invalid default value.*'matrix'"):
            AppSettings()

    def test_annotated_collection_constraint_rejected(self):
        """Collection-level Meta constraints (e.g. max_length) are enforced."""

        class AppSettings(BaseSettings):
            emails: Annotated[list[EmailStr], msgspec.Meta(max_length=2)] = [
                "a@b.com",
                "c@d.org",
                "e@f.org",
            ]

        with pytest.raises(ValueError, match="Invalid default value.*'emails'"):
            AppSettings()

    def test_annotated_collection_valid(self):
        class AppSettings(BaseSettings):
            emails: Annotated[list[EmailStr], msgspec.Meta(max_length=2)] = [
                "a@b.com",
                "c@d.org",
            ]

        s = AppSettings()
        assert len(s.emails) == 2
        assert all(isinstance(e, EmailStr) for e in s.emails)

    def test_list_of_instances_round_trip(self):
        """Defaults holding already-validated instances are re-validated."""

        class AppSettings(BaseSettings):
            emails: list[EmailStr] = [EmailStr("a@b.com")]

        s = AppSettings()
        assert isinstance(s.emails[0], EmailStr)
        assert s.emails[0] == "a@b.com"

    def test_plain_mutable_default_not_shared(self):
        """Mutable defaults must not be shared between instances."""

        class AppSettings(BaseSettings):
            tags: list[str] = ["x", "y"]

        s1 = AppSettings()
        s2 = AppSettings()
        assert s1.tags == ["x", "y"]
        assert s1.tags is not s2.tags

        s1.tags.append("z")
        assert "z" not in s2.tags
        assert AppSettings().tags == ["x", "y"]

    def test_user_provided_default_factory_passes_through(self):
        """Users may opt out with their own msgspec.field(default_factory)."""

        class AppSettings(BaseSettings):
            tags: list[str] = msgspec.field(default_factory=lambda: ["custom"])

        s = AppSettings()
        assert s.tags == ["custom"]

    def test_validated_mutable_default_copied_per_instance(self):
        """Validated custom-typed mutable defaults are also isolated."""

        class AppSettings(BaseSettings):
            emails: list[EmailStr] = ["a@b.com"]

        s1 = AppSettings()
        s2 = AppSettings()
        assert isinstance(s1.emails[0], EmailStr)
        assert s1.emails is not s2.emails

        s1.emails.append(EmailStr("mutated@exemplo.com"))
        assert len(s2.emails) == 1

    def test_optional_collection_none_default(self):
        class AppSettings(BaseSettings):
            emails: list[EmailStr] | None = None

        s = AppSettings()
        assert s.emails is None

    def test_env_values_still_override_validated_default(self, monkeypatch):
        """Defaults validation must not break env-var override behavior."""

        class AppSettings(BaseSettings):
            emails: list[EmailStr] = ["default@exemplo.com"]

        monkeypatch.setenv("EMAILS", '["env1@exemplo.com", "env2@exemplo.com"]')
        s = AppSettings()
        assert all(isinstance(e, EmailStr) for e in s.emails)
        assert s.emails == ["env1@exemplo.com", "env2@exemplo.com"]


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
