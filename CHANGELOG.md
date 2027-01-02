# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.20.0] - 2027-01-01

### Added
- Added optional native `json_guard.copy_plain_tree` and `same_plain_tree` for alias-free builtin history snapshots and exact structural comparison.
- Added optional native `json_guard.json_tree_size` for counting compact JSON bytes without encoding supported plain trees.
- Extended `project_chatml` and `chatml_json_parts` with optional `include_commentary` and `include_message_ids` flags for observer snapshots.

### Changed
- Accelerated `json_utf8_blocks` emission of long Latin-1 and wide Unicode strings by processing vector blocks instead of rescanning per code point.
- Native `json_guard` compilation is now the default for supported Linux x86-64 CPython wheel builds. CI verifies installed native wheels for CPython 3.11 through 3.14 and free-threaded 3.14, and release publication reuses the tested artifacts.

## [0.19.0] - 2026-12-29

### Added
- Added optional `json_guard.chatml_json_parts` to project plain ChatML records directly into JSON parts while sharing long strings and preserving tool call grouping.

## [0.18.0] - 2026-12-29

### Added
- Added `json_guard.json_size_cache` and optional cache arguments to `project_chatml` and `json_size_step` for reusing the escaped sizes of immutable text slices.

## [0.17.0] - 2026-12-29

### Added
- Added the optional `json_guard.project_chatml` helper for plain tool conversations that omit reasoning, phase labels and message IDs.

### Changed
- Accelerated JSON escape counting for ASCII runs in wide Unicode strings on SSE2 builds.

## [0.16.0] - 2026-12-28

### Added
- Added `json_guard.json_size_step` for resumable byte counts across JSON upload fragments.

### Changed
- Accelerated inline Unicode literals in `json_text_parts` on SSE2 builds.

## [0.15.1] - 2026-12-28

### Changed
- Accelerated `json_guard.json_string_size` on SSE2 builds while retaining scalar counting on other platforms.

## [0.15.0] - 2026-12-28

### Added
- Optional native `json_guard.json_text_parts` snapshots text records into immutable JSON fragments while sharing long strings for streaming.

## [0.14.0] - 2026-12-28

### Added
- Optional native `json_guard.json_utf8_blocks` streams JSON-quoted Unicode strings and raw bytes in bounded blocks, including across UTF-8 character boundaries.

## [0.13.0] - 2026-12-28

### Added
- Optional native `json_guard.project_map_prefix` selects ordered string fields from tagged records and reports where the caller should resume processing.

## [0.12.0] - 2026-12-28

### Added
- Optional native `json_guard.validate_indexed_maps` and `capture_indexed_maps` for streamed MessagePack validation and bounded retention of matching rows.
- Optional native `json_guard.eligible_text_indices` and `string_identity_mask` for selecting long text fields and locating exact string objects in nested records.
- Optional native `json_guard.ascii_buffer` for read-only access to ASCII strings without copying.
- Optional native `json_guard.json_string_size`, `escape_ascii` and `json_ascii_blocks` for measuring escaped JSON strings, escaping ASCII ranges and streaming immutable JSON blocks.

## [0.11.0] - 2026-12-27

### Added
- Optional native `json_guard.distinct_strings` for ordered string field collection.

## [0.10.0] - 2026-12-27

### Added
- Optional native `json_guard.unique_strings` for checking a field of a list of dictionaries.

## [0.9.1] - 2026-12-26

### Changed
- Validate UTF-8 keys and values in native tagged MessagePack maps without decoding strings.

## [0.9.0] - 2026-12-26

### Added
- Optional native `json_guard.msgpack_map` for checking tagged JSON-compatible MessagePack maps without decoding a tree.
- Optional `json_guard.copy_flat` for shallow Python records containing only immutable builtins.

## [0.8.0] - 2026-12-26

### Added
- Native `json_guard.omit_string` for projecting compact JSON in a private bytearray.

## [0.7.0] - 2026-12-26

### Added
- Optional native JSON guard for GIL-enabled CPython 3.11–3.14 on Linux x86-64.

## [0.6.0] - 2026-11-29

### Changed
- **Dropped Python 3.10 support** - Python 3.10 reached end-of-life in
  October 2026 and no longer receives security fixes. The minimum supported
  version is now Python 3.11 (`requires-python = ">=3.11"`), the CI matrix
  runs 3.11/3.12/3.13, and the `typing-extensions` and `exceptiongroup`
  backport dependencies have been dropped from the lock file.

### Fixed
- **Build distribution CI job** - pin `hatchling>=1.27,<1.30` in
  `[build-system]`: hatchling 1.30+ emits core metadata 2.5, which the
  latest available twine (6.2.0) rejects, so `uv build` + `twine check`
  was failing on every current PR (the unpinned build resolves hatchling
  1.33.0). Relax the pin once twine supports metadata 2.5.
- **Default values are now validated** - msgspec applies struct defaults
  directly (bypassing `dec_hook`), so invalid defaults like
  `email: EmailStr = "not-an-email"` or `port: PositiveInt = -10` were
  silently accepted. Defaults for custom types and `Meta`-constrained
  scalars are now validated/coerced at settings-class creation time.
- **Collection defaults are validated element-by-element** - defaults for
  `list`/`set`/`tuple`/`dict` fields with validating element types (e.g.
  `list[EmailStr]`, `dict[str, PositiveInt]`, including `Meta` constraints
  on the collection itself) are round-tripped through the same decode
  pipeline used for env/kwargs values.
- **Mutable defaults now work (and are isolated per instance)** - msgspec
  rejects non-empty mutable collection defaults as unsafe (shared between
  instances). Validated mutable defaults are now converted to
  `msgspec.field(default_factory=...)`, so `tags: list[str] = ["x"]` works
  and mutations on one instance no longer leak to others.
- **`model_dump_json()` no longer fails for custom-typed fields** - the
  output encoder now uses `enc_hook`, so fields holding real `EmailStr`,
  `HttpUrl`, `ByteSize`, etc. values can be serialized. `SecretStr` values
  are masked in the output.
- **kwargs with already-validated instances no longer fail** - the internal
  encoder now uses an input `enc_hook`, so `AppSettings(email=EmailStr(...))`
  round-trips correctly. `SecretStr` instances keep their real value on
  input (masking only applies to output serialization).
- **`ConStr` works as a field annotation** - a bare `ConStr` field no longer
  raises `NotImplementedError` in `dec_hook` (it behaves as an unconstrained
  `str`). For declarative constraints, use
  `Annotated[str, msgspec.Meta(min_length=..., pattern=...)]`.
- **`schema()` works with custom types** - a `schema_hook` is now provided,
  mapping custom types to JSON Schema (`EmailStr` → `format: email`,
  `HttpUrl` → `format: uri`, `ByteSize` → `integer, minimum: 0`, etc.).
- Added regression tests covering all the above (37 new tests, 267 total)

## [0.5.1] - 2026-03-22

### Added
- **`env_nested_delimiter` implementation** - Previously declared but not functional, now fully implemented with delimiter-aware env var scanning, recursive type resolution, and nested dict unfolding (contributed by [@FatJun](https://github.com/FatJun) in [#49](https://github.com/msgflux/msgspec-ext/pull/49))
- `env_nested_max_depth` config option to limit nesting depth (0 = unlimited)
- `load_dotenv` exported in public API (`from msgspec_ext import load_dotenv`)
- 10 new tests for nested delimiter functionality

### Changed
- `env_nested_delimiter` default changed from `"__"` to `None` (opt-in behavior)

### Fixed
- `env_nested_delimiter` was declared in `SettingsConfigDict` but never used ([#48](https://github.com/msgflux/msgspec-ext/issues/48))

## [0.5.0] - 2025-12-03

### Added
- **26 Custom Validators** - Complete validation library extending msgspec
  - 🔢 **Numeric Constraints (8 types)**: `PositiveInt`, `NegativeInt`, `NonNegativeInt`, `NonPositiveInt`, `PositiveFloat`, `NegativeFloat`, `NonNegativeFloat`, `NonPositiveFloat`
  - 🌐 **Network & Hardware (4 types)**: `IPv4Address`, `IPv6Address`, `IPvAnyAddress`, `MacAddress`
  - ✉️ **String Validators (4 types)**: `EmailStr`, `HttpUrl`, `AnyUrl`, `SecretStr`
  - 🗄️ **Database (3 types)**: `PostgresDsn`, `RedisDsn`, `PaymentCardNumber`
  - 📁 **Path Validators (2 types)**: `FilePath`, `DirectoryPath`
  - 💾 **Storage & Dates (3 types)**: `ByteSize`, `PastDate`, `FutureDate`
  - 🎯 **Constrained Strings (2 types)**: `ConStr`
- **msgspec.Struct Support** - All validators now work seamlessly with both `BaseSettings` and `msgspec.Struct`
- **Serialization Hooks** - `dec_hook` and `enc_hook` for JSON/MessagePack serialization
- **Re-exported msgspec types** - `Raw` and `UNSET` for convenience
- Comprehensive integration tests (18 new tests, 220 total)
- Advanced validator examples (`examples/07_advanced_validators.py`)

### Changed
- **Enhanced README** - Complete overhaul emphasizing dual nature: settings management AND validation library
- **Use Cases Section** - Real-world examples for API validation, configuration files, and message queues
- **Documentation** - Added output examples for `model_dump()` and `model_dump_json()`
- **Project Description** - Updated to reflect evolution from settings-only to comprehensive validation library

### Documentation
- Added msgspec.Struct usage examples throughout README
- Documented all 26 validators with code examples
- Added "Type Support" section linking to msgspec native types
- Improved Quick Start with both BaseSettings and msgspec.Struct examples
- Added practical use cases: API Request/Response, Config Files, Message Queues

### Developer Experience
- All validators type-safe and fully documented
- Works with both environment variables (BaseSettings) and direct JSON/MessagePack (msgspec.Struct)
- Zero breaking changes - fully backward compatible

## [0.4.0] - 2025-12-03

### Added
- Custom `.env` parser implementation (117.5x faster than pydantic-settings)
- Zero-dependency .env file parsing (removed python-dotenv)
- Smart caching for .env files (169x faster on repeated loads)

### Changed
- **BREAKING**: Replaced python-dotenv with custom fast parser
- Updated benchmark results: 7x faster than pydantic-settings (Google Colab)
- Improved cold start performance: 0.353ms vs 2.47ms (pydantic)
- Enhanced warm load performance: 0.011ms vs 1.86ms (pydantic)

### Performance
- Cold start: **7.0x faster** than pydantic-settings
- Warm loads: **169x faster** than pydantic-settings
- .env parsing: **117.5x faster** than pydantic-settings

## [0.3.4] - 2025-12-02

### Fixed
- Minor bug fixes and stability improvements

## [0.3.3] - 2025-12-02

### Fixed
- Resolved publish workflow failures in CI/CD pipeline
- Fixed version extraction in release automation

## [0.3.2] - 2025-12-02

### Added
- CodeQL security scanning workflow
- Automatic PR labeling workflow
- Monthly pre-commit hook auto-update workflow

### Changed
- Aligned all GitHub Actions workflows with msgtrace-sdk standards
- Updated publish workflow to automatically create release tags
- Disabled labeler workflow for fork PRs (prevents failures)

### Fixed
- Fixed publish workflow version extraction (now uses grep instead of Python import)

## [0.3.1] - 2025-12-02

### Added
- `uv.lock` file for reproducible builds across environments

### Changed
- Improved dependency management with lock file

## [0.3.0] - 2025-12-02

### Added
- Comprehensive benchmark suite with statistical analysis
- Support for nested configuration via environment variables
- Detailed performance comparison documentation
- Example files demonstrating nested settings

### Changed
- Moved benchmark files to dedicated `/benchmark` directory
- Updated performance benchmarks: **3.8x faster** than pydantic-settings
- Enhanced benchmark with 10 runs and statistical validation
- Improved README with accurate, reproducible performance claims

### Fixed
- Merge-bot workflow now correctly handles PR branch checkouts
- Lint and formatting issues in benchmark code
- Field ordering in struct creation (required before optional)

## [0.2.0] - 2025-01-20

### Added
- Support for `Optional` fields with proper None handling
- JSON parsing for list and dict types from environment variables
- `model_dump()` method for serialization to dict
- `model_dump_json()` method for JSON serialization
- `schema()` method for JSON Schema generation

### Changed
- Improved type conversion for complex types
- Enhanced error messages for validation failures

### Fixed
- Boolean conversion edge cases (true/false/1/0/yes/no)
- Type handling for nested structures

## [0.1.0] - 2025-01-15

### Added
- Initial release of msgspec-ext
- `BaseSettings` class for environment-based configuration
- `.env` file support via python-dotenv
- Type validation using msgspec
- Support for common types: str, int, float, bool, list, dict
- Field prefixes (`env_prefix`) and delimiters (`env_nested_delimiter`)
- Case-sensitive and case-insensitive matching
- JSON schema generation
- Performance optimizations with bulk JSON decoding
- Comprehensive test suite (22 tests)
- Examples demonstrating basic usage, prefixes, .env files, and advanced types

### Performance
- **3.8x faster** than pydantic-settings in initial benchmarks
- Bulk validation in C via msgspec (zero Python loops)
- Cached encoders/decoders for repeated use

[Unreleased]: https://github.com/msgflux/msgspec-ext/compare/v0.20.0...HEAD
[0.20.0]: https://github.com/msgflux/msgspec-ext/compare/v0.19.0...v0.20.0
[0.19.0]: https://github.com/msgflux/msgspec-ext/compare/v0.18.0...v0.19.0
[0.18.0]: https://github.com/msgflux/msgspec-ext/compare/v0.17.0...v0.18.0
[0.17.0]: https://github.com/msgflux/msgspec-ext/compare/v0.16.0...v0.17.0
[0.16.0]: https://github.com/msgflux/msgspec-ext/compare/v0.15.1...v0.16.0
[0.15.1]: https://github.com/msgflux/msgspec-ext/compare/v0.15.0...v0.15.1
[0.15.0]: https://github.com/msgflux/msgspec-ext/compare/v0.14.0...v0.15.0
[0.14.0]: https://github.com/msgflux/msgspec-ext/compare/v0.13.0...v0.14.0
[0.13.0]: https://github.com/msgflux/msgspec-ext/compare/v0.12.0...v0.13.0
[0.5.1]: https://github.com/msgflux/msgspec-ext/compare/v0.5.0...v0.5.1
[0.5.0]: https://github.com/msgflux/msgspec-ext/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/msgflux/msgspec-ext/compare/v0.3.4...v0.4.0
[0.3.4]: https://github.com/msgflux/msgspec-ext/compare/v0.3.3...v0.3.4
[0.3.3]: https://github.com/msgflux/msgspec-ext/compare/v0.3.2...v0.3.3
[0.3.2]: https://github.com/msgflux/msgspec-ext/compare/v0.3.1...v0.3.2
[0.3.1]: https://github.com/msgflux/msgspec-ext/compare/v0.3.0...v0.3.1
[0.3.0]: https://github.com/msgflux/msgspec-ext/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/msgflux/msgspec-ext/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/msgflux/msgspec-ext/releases/tag/v0.1.0
