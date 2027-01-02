<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="https://raw.githubusercontent.com/msgflux/msgspec-ext/main/docs/assets/msgspec-ext-logo-dark.png">
    <source media="(prefers-color-scheme: light)" srcset="https://raw.githubusercontent.com/msgflux/msgspec-ext/main/docs/assets/msgspec-ext-logo-light.png">
    <img alt="msgspec-ext" src="https://raw.githubusercontent.com/msgflux/msgspec-ext/main/docs/assets/msgspec-ext-logo-light.png" width="340">
  </picture>
</p>

<p align="center">
  <b>High-performance settings management and validation library powered by <a href="https://github.com/jcrist/msgspec">msgspec</a></b>
</p>

<p align="center">
  <a href="https://github.com/msgflux/msgspec-ext/actions/workflows/ci.yml"><img src="https://github.com/msgflux/msgspec-ext/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://pypi.org/project/msgspec-ext/"><img src="https://img.shields.io/pypi/v/msgspec-ext.svg" alt="PyPI"></a>
  <a href="https://pypi.org/project/msgspec-ext/"><img src="https://img.shields.io/pypi/pyversions/msgspec-ext.svg" alt="Python Versions"></a>
  <a href="https://github.com/msgflux/msgspec-ext/blob/main/LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License"></a>
</p>

<p align="center">
  <a href="https://vilsonrodrigues.medium.com/msgspec-ext-high-performance-settings-management-and-validation-library-extending-msgspec-859a8598cccb">📖 Read the announcement on Medium</a>
</p>

## Features

- ⚡ **7x faster than pydantic-settings** - Built on [msgspec](https://github.com/jcrist/msgspec)'s high-performance validation
- 🎯 **26 built-in validators** - Email, URLs, IP addresses, MAC addresses, dates, storage sizes, and more
- 🔧 **Drop-in API compatibility** - Familiar interface, easy migration from pydantic-settings
- 📦 **All msgspec types supported** - Full compatibility with [msgspec's rich type system](https://jcristharif.com/msgspec/supported-types.html)
- 🔐 **Type-safe** - Complete type hints and validation
- 📁 **.env support** - Fast built-in .env parser (169x faster cached loads)
- 🎨 **Nested settings** - Support for complex configuration structures
- 🪶 **Zero dependencies** - Only msgspec required

## Installation

Using pip:
```bash
pip install msgspec-ext
```

Using uv (recommended):
```bash
uv add msgspec-ext
```

## Optional JSON guard

Wheel builds on Linux x86-64 for CPython 3.11 through 3.14 and free-threaded
CPython 3.14 compile the native guard by default. macOS, Windows, and Linux
ARM64 are explicit pure-Python packaging targets and keep the universal wheel
until native wheels are built and tested there. Always provide a fallback.

On CPython 3.14t, importing the native guard leaves the GIL disabled.
Tree readers retain strong references to the immediate children of each
active container. Concurrent reads can share a size cache or block iterator.
Synchronize writers when a consistent view across containers or calls is
required. In particular, keep inputs stable between validation and reuse.

```python
try:
    from msgspec_ext.json_guard import eligible
except ImportError:
    eligible = None

payload = {"messages": ["hello", None, 1.5]}
can_reuse = eligible is not None and eligible(payload, 512, 262144)
```

This example reserves non-ASCII string values of 512 through 262144 Python
characters for a separate processing step. Pass 1 and 0 to disable that
exclusion. Keys must be exact strings. Values must be exact dictionaries,
lists, strings, integers, finite floats, booleans or None. The predicate
does not call conversion hooks or copy the tree. It declines cycles,
more than 64 nested containers and walks over 65536 values including
repeated references. False means the caller should use its normal path.
True does not guarantee encodability, for example with lone surrogates.

### Measuring escaped JSON text

The optional `json_string_size(text, start, stop)` helper counts UTF-8 bytes
between the quotes of a JSON string, using the escaping rules of the default
msgspec JSON encoder. It reads the original Python string without allocating
a substring or populating a UTF-8 cache. Offsets count Python characters
and must satisfy `0 <= start <= stop <= len(text)`.

```python
import msgspec

try:
    from msgspec_ext.json_guard import json_string_size
except ImportError:
    json_string_size = None

text = 'Hello, "世界"'
count = json_string_size(text, 0, len(text)) if json_string_size else None
size = len(msgspec.json.encode(text)) if count is None else count + 2
```

The example includes both quotes in the final byte count. A surrogate in
the requested range returns `None` so the encoder can report invalid input.
For large strings, callers can count consecutive ranges and add the two
quotes once.

### Escaping an ASCII range

The optional `escape_ascii(text, start, stop)` helper returns escaped JSON
bytes without the surrounding quotes. It reads the selected range directly
from an ASCII string. The same bounds as `json_string_size` apply. If the
original string contains any non-ASCII character, the helper returns `None`.

```python
import msgspec

try:
    from msgspec_ext.json_guard import escape_ascii
except ImportError:
    escape_ascii = None

text = 'log: "hello"'
part = escape_ascii(text, 5, len(text)) if escape_ascii else None
if part is None:
    part = msgspec.json.encode(text[5:])[1:-1]
```

This escapes the selected text, including both literal quote characters.
For streaming, put one pair of JSON quotes around the entire sequence of
fragments. Bound each range since a control character may need six bytes.

### Counting encoded JSON without allocating bytes

`json_tree_size(value)` returns the compact UTF-8 JSON byte length of a plain
tree without allocating the encoded body. It supports exact dictionaries with
string keys, lists, strings, booleans, `None` and signed 64-bit integers.
Floats, bytes, tuples, non-string keys, larger integers, surrogates and
unsupported objects return `None` so callers keep the normal encoder path.
The walk is bounded to 64 container levels and 1,048,576 values.

### Snapshotting text records for JSON streaming

The optional native helper `json_text_parts(value, minimum, depth)` snapshots
a tree of plain lists, string-keyed dictionaries, strings, booleans and
`None`. It emits compact JSON bytes in chunks of up to 64 KiB and retains
strings at least `minimum` characters long by reference for later escaping.

```python
from msgspec_ext.json_guard import json_text_parts, json_utf8_blocks

records = [{"message": "Olá 🌍" * 200, "done": True}]
parts = json_text_parts(records, 512, 64)
if parts is not None:
    records.clear()
    body = b"".join(json_utf8_blocks(parts, 65536))
```

Here the snapshot survives clearing the original list. Consume blocks
individually for bounded uploads. Use the normal serializer when the helper
is unavailable or returns `None`, including for numbers, unsupported types,
cycles, excess depth or more than 65,536 values. Keys do not count toward
the value budget. The root is at depth zero. Accepted limits are 1 to 10,922
characters and 0 to 64 levels. Invalid inline surrogates cause a fallback.
Shared strings are validated when emitted.

To count the same bytes without materializing the upload, resume from the
cursor returned by each call. This loop measures the snapshot above.

```python
from msgspec_ext.json_guard import json_size_step

if parts is not None:
    index = offset = size = 0
    while index < len(parts):
        step = json_size_step(parts, index, offset, 256 * 1024)
        if step is None:
            raise ValueError("Invalid Unicode in JSON body")
        index, offset, count = step
        size += count
    assert size == len(body)
```

Use the same tuple of exact bytes and strings throughout. The cursor holds
the part index and character offset. The count includes quotes and escapes.
The positive byte budget is a target. Each step finishes the current bytes
fragment or string slice (up to 10,922 characters) and handles at most 4,096
fragments or slices. Async callers can yield control between steps.

### Streaming JSON blocks

The optional `json_ascii_blocks(parts, block_size)` iterator copies exact
`bytes` fragments verbatim and quotes and escapes exact ASCII strings.
Pass a tuple of these immutable values and a positive byte limit. Supply
only trusted, pre-serialized JSON syntax as bytes. The helper does not
validate raw fragments or insert separators.

```python
import msgspec

try:
    from msgspec_ext.json_guard import json_ascii_blocks
except ImportError:
    json_ascii_blocks = None

parts = (b'{"text":', 'say "hello"', b'}')
if json_ascii_blocks is not None:
    blocks = json_ascii_blocks(parts, 8)
else:
    data = b"".join(p if type(p) is bytes else msgspec.json.encode(p) for p in parts)
    blocks = (data[i : i + 8] for i in range(0, len(data), 8))
```

Each block contains eight bytes except for a possibly shorter final block.
A boundary can split an escape. Consume the blocks in order, and create
a fresh iterator to replay them. The iterator retains the tuple for its
lifetime. For Unicode strings, the optional `json_utf8_blocks` iterator has
the same interface and accepts exact Python strings of any storage width.

```python
from msgspec_ext.json_guard import json_utf8_blocks

parts = (b'{"text":', "Olá 🌍", b"}")
body = b"".join(json_utf8_blocks(parts, 3))
assert body == '{"text":"Olá 🌍"}'.encode()
```

The example joins blocks to verify the body. When uploading, send each
block as bytes. A block can end inside a UTF-8 character or a JSON escape.
Unpaired surrogates in strings raise `UnicodeEncodeError` during iteration.
Raw bytes are copied unchanged. Use the ordinary JSON encoder if the
native function is unavailable.

### Borrowing ASCII text as UTF-8 bytes

The optional `ascii_buffer` helper exposes an exact ASCII string as a
read-only buffer without copying its payload. It returns `None` for other
inputs, including non-ASCII text and string subclasses.

```python
from zlib import crc32

try:
    from msgspec_ext.json_guard import ascii_buffer
except ImportError:
    ascii_buffer = None

text = "record 42"
buffer = ascii_buffer(text) if ascii_buffer is not None else None
checksum = crc32(text.encode() if buffer is None else buffer)
```

This computes the same checksum as encoding the string as UTF-8 first.
The buffer and any views of it keep the original string alive. Use them
only for the duration of the operation to avoid retaining large strings.

### Finding large text fields during validation

`eligible_text_indices` validates a plain dictionary with the same limits as
`eligible(value, 1, 0)`. It returns positions in a named top-level list where
a direct dictionary field is a string of at least the requested number of
Python characters. It returns an empty tuple if no positions qualify, including
when the list is absent. Invalid trees and more than 64 matches return
`None`, so callers can fall back without using a partial result.

```python
try:
    from msgspec_ext.json_guard import eligible_text_indices
except ImportError:
    eligible_text_indices = None

payload = {"items": [{"body": "hi"}, {"body": "hello"}]}
positions = None
if eligible_text_indices is not None:
    positions = eligible_text_indices(payload, "items", "body", 5)
```

Here a supported native build returns `(1,)`. Keep the input unchanged
until the positions have been consumed. If the result is `None`, use the
normal validation and field selection path.

### Removing a string field after encoding

The optional native module can also remove a top-level string field from
a private bytearray containing compact JSON produced by msgspec.

```python
import msgspec

try:
    from msgspec_ext.json_guard import omit_string
except ImportError:
    omit_string = None

record = {"id": "a", "text": "hello"}
buffer = bytearray(msgspec.json.encode(record))
if omit_string is None or not omit_string(buffer, msgspec.json.encode("id")):
    buffer = bytearray(msgspec.json.encode({"text": record["text"]}))
```

The example keeps the encoded text field and removes the id. Pass an encoded
string key including its quotes. Only use freshly encoded objects with unique
keys and exclusive ownership of the buffer. This operation scans backwards
and skips nested fields. It does not validate arbitrary JSON. A missing key,
a non-string value or an exported buffer returns False without mutation.
On success the bytearray is resized in place, so aliases see the change.

### Checking tagged MessagePack maps

When only validation is needed, the optional native guard can recognize a
subset of MessagePack records without constructing the decoded tree.

```python
import msgspec

try:
    from msgspec_ext.json_guard import msgpack_map
except ImportError:
    msgpack_map = None

data = msgspec.msgpack.encode([1, {"name": "job", "count": 2}])
verified = msgpack_map is not None and msgpack_map(data, 1)
```

Here the second argument is the expected version tag. A true result proves
the complete bytes object is a compact two-element array with that positive
fixint tag (0 through 127) and a map. Nested values may contain valid UTF-8 text,
integers, finite floats, booleans, nulls, arrays and maps with UTF-8 string
keys. The guard checks representation only. It does not check application
fields or key uniqueness.

Use the normal decoder whenever the result is false. Valid records may
fall back, including other encodings of the envelope
and values deeper than 32 levels below the top-level map.

### Checking MessagePack inside SQLite

Native Linux wheels include a SQLite extension built with the SQLite
development headers. On Python 3.12+ with connection-local extension
controls, install it on a private connection before sharing the connection.

```python
import sqlite3
import msgspec
from msgspec_ext.sqlite_guard import install

db = sqlite3.connect(":memory:")
try:
    data = msgspec.msgpack.encode([1, {"name": "job"}])
    if install(db):
        verified = db.execute("SELECT msgspec_map(?, 1)", (data,)).fetchone()[0]
    else:
        verified = False
finally:
    db.close()
```

The SQL function checks the same subset as `msgpack_map` directly on a
borrowed BLOB. A zero result requires normal decoding. SQL views and triggers
cannot invoke it. Installation restores the previous loading setting and
returns false when the bundled library or connection support is unavailable.
The universal wheel keeps the Python installer without the native library.

### Validating indexed MessagePack rows

For a bounded batch such as a database cursor, the optional native helper
can validate tagged maps and check coverage in one pass. It tracks one
byte per expected position and consumes the iterator without accumulating
a list of payloads.

```python
import msgspec

try:
    from msgspec_ext.json_guard import validate_indexed_maps
except ImportError:
    validate_indexed_maps = None


def reject_unknown(index, data):
    raise ValueError(f"Unsupported frame at position {index}")


frame = msgspec.msgpack.encode([1, {"name": "job"}])
if validate_indexed_maps is not None:
    rows = iter([(2, frame), (0, frame)])
    missing = validate_indexed_maps(rows, 3, 1, reject_unknown)
    assert missing == 1
```

The example expects three positions and reports the first missing one.
The result is `None` when all positions occur. Rows must be exact tuples
of an integer index and a payload. Indices start at zero and must be less
than the supplied count. Rows can arrive in any order, and every occurrence
is checked even when indices repeat.

The same compact format and tag limits as `msgpack_map` apply. For any payload
outside that subset, the helper calls the validator with the index and
payload. Return exactly `True` to accept it or raise an exception to reject
it. This example rejects all such frames. An application supporting legacy
formats can instead decode and validate them in this callback. Iterator and
validator exceptions stop processing immediately. Supply the count from
your bounded request and keep a normal validation path for installations
without the native module.

### Retaining validated rows within a byte budget

The optional native helper `capture_indexed_maps` uses the same row format,
tag and validator. Supply a bounded list or tuple of records in the desired
output order. Each position must have an exact dictionary with a nonempty
string identifier under the specified field.

```python
import msgspec
from msgspec_ext.json_guard import capture_indexed_maps


def reject_unknown(index, data):
    raise ValueError(f"Unsupported frame at position {index}")


records = [{"id": "first"}, {"id": "second"}]
frame = msgspec.msgpack.encode([1, {"name": "job"}])
rows = iter([(1, frame), (0, frame)])
missing, remaining, items = capture_indexed_maps(
    rows, records, 1, reject_unknown, "id", 4096, 96
)
assert missing is None and remaining > 0
assert items == [(frame, "first", True), (frame, "second", True)]
```

The example retains references to the original validated payloads in record
order. Each occurrence consumes `sys.getsizeof(payload)` plus
`sys.getsizeof(identifier)` and the supplied overhead (96 bytes here).
This estimates retained bytes, excluding temporary working memory.
Both budget and overhead are nonnegative integers. Reaching the budget,
an invalid identifier or a repeated position disables retention for the
whole batch. Validation continues even after retention stops. The result
then contains zero remaining bytes and `None` for items. A missing position
also discards the batch and returns the first gap in the first result field.

### Copying flat Python containers

Use the optional native helper to detach a shallow record without traversing
it in Python. Provide a fallback for nested or custom types.

```python
from copy import deepcopy

try:
    from msgspec_ext.json_guard import copy_flat
except ImportError:
    copy_flat = None

record = {"role": "user", "content": "hello"}
snapshot = copy_flat(record) if copy_flat is not None else None
if snapshot is None:
    snapshot = deepcopy(record)
```

The result is a separate list or dictionary with the same immutable values.
Only exact lists and dictionaries with exact string keys qualify. Supported
leaves are exact strings, bytes, integers, floats, booleans and None.
This is a Python copy operation. It preserves non-finite floats and bytes
and makes no guarantee about JSON encodability. Nested containers and
subclasses return None without invoking custom copy hooks.

For a full nested history tree, `copy_plain_tree(value)` validates and copies
in one native pass, sharing immutable leaves by identity and rejecting cycles,
repeated mutable containers, subclasses and deep walks with `None`.
`same_plain_tree(source, copied)` performs the matching exact comparison:
leaf identity is preserved, dictionary insertion order is checked, and custom
equality/copy hooks are never called. The comparison returns `False` if it
visits more than 65,536 values, counting the root and every repeated value.
Dictionary keys do not count toward this limit.

### Checking nested snapshots

The optional native `is_plain_tree` checks exact lists and dictionaries with
exact string keys and the same immutable leaves as `copy_flat`. It rejects
cycles, shared containers and custom types without calling user hooks.

```python
from msgspec_ext.json_guard import is_plain_tree

child = ["value"]
assert is_plain_tree([child, child]) is False
assert is_plain_tree([child, child.copy()]) is True
```

Only a result of `True` proves that copying each occurrence independently
preserves mutable object identity relationships. The proof applies until
the input changes. The result is `None` if the walk exceeds 64 container
levels or 65,536 values (including the root), or scratch allocation fails.
Use an alias-preserving fallback in that case.

### Tracking pending records

The optional native `pending_records` helper scans a list of tagged dictionaries.
It returns the length of the latest prefix with no open records and a dictionary
of the remaining IDs mapped to their original rows.

```python
from msgspec_ext.json_guard import pending_records

actions = {"begin": True, "finish": False}
rows = [{"event": "begin", "key": "x"}, {"event": "finish", "id": "x"}]
through, pending = pending_records(rows, 0, "event", "key", "id", actions)
assert (through, pending) == (2, {})

rows.append({"event": "begin", "key": "y"})
through, pending = pending_records(rows, through, "event", "key", "id", actions)
assert through == 2
assert pending["y"] is rows[2]
```

Here `True` opens or replaces a record and `False` closes it. Unknown tags
and unmatched closes are ignored. A missing, empty or `None` primary key
uses the fallback field. Only nonempty string IDs participate. Replacing
a record preserves insertion order, while reopening a closed ID puts it
at the end.

Resume only from a known empty boundary in an unchanged prefix. Restart
at zero after edits. The helper checks the range of the offset and trusts
the caller to establish this invariant. Supply an exact list, an integer
offset, three exact string field names and a dict of string tags to booleans.
Unsupported rows, keys or field types return `None` for a Python fallback.

### Finding strings by identity

The optional native helper reports which target objects are present in a
tree. Bit zero corresponds to the first target. Equal text in a separate
object does not match.

```python
from msgspec_ext.json_guard import string_identity_mask

text = "history " * 100
targets = (text, text.encode().decode(), text)
mask = string_identity_mask([{"content": text}], targets)
assert mask == 0b101
```

The search checks exact strings and descends through plain lists and dict
values. Keys, subclasses and other containers are ignored. Supply an exact
tuple of up to 64 exact strings. Invalid targets, cycles, more than 64
container levels or more than 65,536 visited nodes return `None` so the
caller can use a fallback. A zero mask means no match.

### Projecting a prefix of tagged records

On supported native builds, select ordered string fields until the first
record that needs application-specific handling.

```python
try:
    from msgspec_ext.json_guard import project_map_prefix
except ImportError:
    project_map_prefix = None

records = [{"kind": "note", "body": "Olá"}, {"kind": "marker"}, {"kind": "other"}]
rules = {"note": (("body",), ("attachment",), ()), "marker": ((), (), ())}
consumed, rows = (0, [])
if project_map_prefix is not None:
    consumed, rows = project_map_prefix(records, "kind", rules)
remaining = records[consumed:]
```

The native call returns two consumed records and one fresh dictionary
containing the body. Resume normal processing at the unknown tag. Each rule
contains three tuples of field names in order. The first selects exact
string values for output, the second forbids keys even if their value is
`None`, and the third requires nonempty strings. Empty output fields skip
a matching record. Missing selected fields, non-string values for selected
fields, and unsupported records end the prefix without consuming that record.

Supply an exact list, an exact string tag field and an exact dictionary
mapping strings to triples of string tuples. Invalid arguments raise
`TypeError`. Records must be exact dictionaries with exact string keys.
Do not mutate the input during projection.

### Projecting plain tool conversations to ChatML

Use the optional native helper for plain ChatML requests. By default it omits
reasoning, phase labels and message IDs; pass `include_commentary=True` and/or
`include_message_ids=True` for observer snapshots. It skips turn, reasoning
and model configuration records. Applications that replay reasoning should
use their normal converter.

```python
from msgspec_ext.json_guard import project_chatml

records = [
    {"type": "message", "role": "assistant", "content": "Reading", "visibility": "commentary"},
    {"type": "function_call", "call_id": "a", "name": "read", "arguments": "{}"},
    {"type": "function_call_output", "call_id": "a", "output": "done"},
]
messages = project_chatml(records)
assert messages[0]["tool_calls"][0]["id"] == "a"
assert messages[1]["role"] == "tool"
```

This folds assistant commentary into the following tool call and emits a
tool response. With `include_commentary=True`, assistant commentary rows emit
`"phase":"commentary"`; with `include_message_ids=True`, assistant messages
emit `"message_id"` from their `item_id` (omitted when absent, empty or
`None`). Consecutive calls share an assistant message. Each output
container is fresh. Only the projected string fields are shared.
Pass an exact list of plain dictionaries with exact string keys. Do not
mutate records during projection. The helper projects selected fields only.
It returns `None` for unsupported records, including provider state on
messages or calls, non-text content and empty argument strings. Fall back
to the original converter for the whole list in that case.

When only the encoded ChatML list is needed, use `chatml_json_parts` to
avoid building intermediate dictionaries. The example below encodes the
same records as above and verifies the exact field order and escaping.

```python
import msgspec
from msgspec_ext.json_guard import chatml_json_parts

parts = chatml_json_parts(records, 512)
if parts is not None:
    data = b"".join(msgspec.json.encode(p) if isinstance(p, str) else p for p in parts)
    assert data == msgspec.json.encode(messages)
```

Bytes contain JSON syntax and inline values. Strings at least `minimum`
characters long are shared and still require JSON quoting. Pass a threshold
from 13 through 10922 so fixed keys stay inline. An optional third argument
accepts the same size cache as `project_chatml`; optional fourth and fifth
boolean arguments enable the same commentary and message-ID flags. The helper
declines inputs over 65536 records and unsupported projections with `None`.
Use the regular converter on fallback. Part boundaries can differ from
`json_text_parts`.

### Reusing JSON sizes across tool calls

On native builds with `json_size_cache`, pass the same cache to projection
and sizing for one private conversation. A cache hit reuses the escaped
length of an identical, immutable string slice. Cursor boundaries and
serialized bytes are unchanged.

```python
from msgspec_ext.json_guard import (
    json_size_cache, json_size_step, json_text_parts, project_chatml,
)

cache = json_size_cache()
records = [{"type": "message", "role": "user", "content": "hello" * 400}]

def measure(records):
    messages = project_chatml(records, cache)
    if messages is None:
        return None
    parts = json_text_parts(messages, 512, 64)
    if parts is None:
        return None
    index = offset = total = 0
    while index < len(parts):
        step = json_size_step(parts, index, offset, 256 * 1024, cache)
        if step is None:
            return None
        index, offset, size = step
        total += size
    return total

first = measure(records)
records.append({"type": "message", "role": "assistant", "content": "hello"})
second = measure(records)
```

The second measurement can reuse the first message's size. Projection
admits exact message content, arguments and tool output of at least 512
characters. Sizing alone never retains new strings. A table has 1,024
slots (about 16 KiB on 64-bit CPython) and **holds strong references** to
admitted strings, including those seen before a projection declines.
These strings may occupy much more memory than the table itself. Drop the
cache when replacing, editing or retiring the history. No global cache is
created. Omit the optional cache argument to use the original behavior.

### Checking a unique string field

Use the optional guard to recognize records with distinct nonempty string
identifiers before taking a fast path.

```python
try:
    from msgspec_ext.json_guard import unique_strings
except ImportError:
    unique_strings = None

rows = [{"id": "abc"}, {"id": "ação"}]
verified = unique_strings is not None and unique_strings(rows, "id")
```

Here both IDs qualify. The check uses a temporary set and accepts an empty
list. It requires an exact list of exact dictionaries and an exact string
field name. It declines non-string or subclass keys encountered before the
field, missing fields, empty strings, string subclasses and duplicates.
Use the application's normal validation when the guard is absent or returns
false. Other values in the records are outside the scope of this check.

### Collecting distinct strings in order

To gather a field for a batch lookup, use the optional native collector.
It accepts repeated values and keeps the first occurrence of each string.

```python
try:
    from msgspec_ext.json_guard import distinct_strings
except ImportError:
    distinct_strings = None

rows = [{"id": "b"}, {"id": "a"}, {"id": "b"}]
ids = distinct_strings(rows, "id") if distinct_strings is not None else None
if ids is None:
    ids = list(dict.fromkeys(row["id"] for row in rows))
assert ids == ["b", "a"]
```

This example assumes valid records. The collector uses the same input
requirements as `unique_strings` except for duplicates. It returns a new
list, including an empty list for no records. A result of `None` leaves
validation and error handling to the caller.

## Quick Start

### With BaseSettings (Environment Variables)

```python
from msgspec_ext import BaseSettings, EmailStr, HttpUrl, PositiveInt

class AppSettings(BaseSettings):
    # Basic types (msgspec native support)
    name: str
    debug: bool = False

    # Numeric validators
    port: PositiveInt = 8000  # Must be > 0
    workers: PositiveInt = 4

    # String validators
    admin_email: EmailStr  # RFC 5321 validation
    api_url: HttpUrl  # HTTP/HTTPS only

# Load from environment variables and .env file
settings = AppSettings()

print(settings.name)  # my-app
print(settings.port)  # 8000
print(settings.admin_email)  # admin@example.com

# Serialize to dict
print(settings.model_dump())
# Output: {
#   'name': 'my-app',
#   'debug': False,
#   'port': 8000,
#   'workers': 4,
#   'admin_email': 'admin@example.com',
#   'api_url': 'https://api.example.com'
# }

# Serialize to JSON
print(settings.model_dump_json())
# Output: '{"name":"my-app","debug":false,"port":8000,"workers":4,"admin_email":"admin@example.com","api_url":"https://api.example.com"}'
```

Set environment variables:
```bash
export NAME="my-app"
export ADMIN_EMAIL="admin@example.com"
export API_URL="https://api.example.com"
```

### With msgspec Structs (Direct Usage)

All validators work directly with msgspec structs for JSON/MessagePack serialization:

```python
import msgspec
from msgspec_ext import EmailStr, IPv4Address, ByteSize, PositiveInt, dec_hook, enc_hook

class ServerConfig(msgspec.Struct):
    host: IPv4Address
    port: PositiveInt
    admin_email: EmailStr
    max_upload: ByteSize

# From JSON (use dec_hook for custom type conversion)
config = msgspec.json.decode(
    b'{"host":"192.168.1.100","port":8080,"admin_email":"admin@example.com","max_upload":"50MB"}',
    type=ServerConfig,
    dec_hook=dec_hook
)

print(config.host)  # 192.168.1.100
print(int(config.max_upload))  # 50000000 (50MB in bytes)

# To JSON (use enc_hook to serialize custom types)
json_bytes = msgspec.json.encode(config, enc_hook=enc_hook)
```

## Type Support

msgspec-ext supports **all msgspec native types** plus **26 additional validators** for common use cases.

### Built-in msgspec Types

msgspec-ext has full compatibility with [msgspec's extensive type system](https://jcristharif.com/msgspec/supported-types.html):

- **Basic**: `bool`, `int`, `float`, `str`, `bytes`, `bytearray`
- **Collections**: `list`, `tuple`, `set`, `frozenset`, `dict`
- **Typing**: `Optional`, `Union`, `Literal`, `Final`, `Annotated`
- **Advanced**: `datetime`, `date`, `time`, `timedelta`, `UUID`, `Decimal`
- **msgspec**: `msgspec.Raw`, `msgspec.UNSET` (re-exported for convenience)

Plus many more - see the [full list in msgspec documentation](https://jcristharif.com/msgspec/supported-types.html).

### Custom Validators (26 types)

msgspec-ext adds **26 specialized validators** for common validation scenarios:

#### 🔢 Numeric Constraints (8 types)

```python
from msgspec_ext import (
    PositiveInt, NegativeInt, NonNegativeInt, NonPositiveInt,
    PositiveFloat, NegativeFloat, NonNegativeFloat, NonPositiveFloat
)

class ServerSettings(BaseSettings):
    port: PositiveInt  # Must be > 0
    offset: NegativeInt  # Must be < 0
    retry_count: NonNegativeInt  # Can be 0 or positive
    balance: NonPositiveFloat  # Can be 0 or negative
```

#### 🌐 Network & Hardware (4 types)

```python
import msgspec
from msgspec_ext import IPv4Address, IPv6Address, IPvAnyAddress, MacAddress

# With BaseSettings
class NetworkSettings(BaseSettings):
    server_ipv4: IPv4Address  # 192.168.1.1
    server_ipv6: IPv6Address  # 2001:db8::1
    proxy_ip: IPvAnyAddress  # Accepts IPv4 or IPv6
    device_mac: MacAddress  # AA:BB:CC:DD:EE:FF

# Or with msgspec.Struct for API responses
class Device(msgspec.Struct):
    name: str
    ip: IPv4Address
    mac: MacAddress

device = msgspec.json.decode(
    b'{"name":"router-01","ip":"192.168.1.1","mac":"AA:BB:CC:DD:EE:FF"}',
    type=Device,
    dec_hook=dec_hook
)
```

#### ✉️ String Validators (4 types)

```python
from msgspec_ext import EmailStr, HttpUrl, AnyUrl, SecretStr

class AppSettings(BaseSettings):
    admin_email: EmailStr  # RFC 5321 validation
    api_url: HttpUrl  # HTTP/HTTPS only
    webhook_url: AnyUrl  # Any valid URL scheme
    api_key: SecretStr  # Masked in logs: **********
```

#### 🗄️ Database & Connections (3 types)

```python
from msgspec_ext import PostgresDsn, RedisDsn, PaymentCardNumber

class ConnectionSettings(BaseSettings):
    database_url: PostgresDsn  # postgresql://user:pass@host/db
    cache_url: RedisDsn  # redis://localhost:6379
    card_number: PaymentCardNumber  # Luhn validation + masking
```

#### 📁 Path Validators (2 types)

```python
from msgspec_ext import FilePath, DirectoryPath

class PathSettings(BaseSettings):
    config_file: FilePath  # Must exist and be a file
    data_dir: DirectoryPath  # Must exist and be a directory
```

#### 💾 Storage & Dates (3 types)

```python
import msgspec
from msgspec_ext import ByteSize, PastDate, FutureDate
from datetime import date

# With BaseSettings
class AppSettings(BaseSettings):
    max_upload: ByteSize  # Parse "10MB", "1GB", etc.
    cache_size: ByteSize  # Supports KB, MB, GB, KiB, MiB, GiB
    founding_date: PastDate  # Must be before today
    launch_date: FutureDate  # Must be after today

# Or with msgspec.Struct for configuration files
class StorageConfig(msgspec.Struct):
    max_file_size: ByteSize
    cache_limit: ByteSize
    cleanup_after: int  # days

config = msgspec.json.decode(
    b'{"max_file_size":"100MB","cache_limit":"5GB","cleanup_after":30}',
    type=StorageConfig,
    dec_hook=dec_hook
)
print(int(config.max_file_size))  # 100000000
```

#### 🎯 Constrained Strings (2 types)

```python
from msgspec_ext import ConStr

class UserSettings(BaseSettings):
    # With constraints
    username: ConStr  # Can use min_length, max_length, pattern

# Usage:
username = ConStr("alice", min_length=3, max_length=20, pattern=r"^[a-z0-9]+$")
```

### Complete Validator List

| Category | Validators |
|----------|-----------|
| **Numeric** | `PositiveInt`, `NegativeInt`, `NonNegativeInt`, `NonPositiveInt`, `PositiveFloat`, `NegativeFloat`, `NonNegativeFloat`, `NonPositiveFloat` |
| **Network** | `IPv4Address`, `IPv6Address`, `IPvAnyAddress`, `MacAddress` |
| **String** | `EmailStr`, `HttpUrl`, `AnyUrl`, `SecretStr` |
| **Database** | `PostgresDsn`, `RedisDsn`, `PaymentCardNumber` |
| **Paths** | `FilePath`, `DirectoryPath` |
| **Storage & Dates** | `ByteSize`, `PastDate`, `FutureDate` |
| **Constrained** | `ConStr` |

See `examples/06_validators.py` and `examples/07_advanced_validators.py` for complete usage examples.

## Use Cases

### API Request/Response Validation

```python
import msgspec
from msgspec_ext import EmailStr, HttpUrl, PositiveInt, ByteSize, dec_hook, enc_hook

class CreateUserRequest(msgspec.Struct):
    email: EmailStr
    age: PositiveInt
    website: HttpUrl
    max_storage: ByteSize

class UserResponse(msgspec.Struct):
    id: int
    email: EmailStr
    website: HttpUrl

# Validate incoming JSON
request = msgspec.json.decode(
    b'{"email":"user@example.com","age":25,"website":"https://example.com","max_storage":"1GB"}',
    type=CreateUserRequest,
    dec_hook=dec_hook
)

print(request.email)  # user@example.com
print(request.age)  # 25
print(int(request.max_storage))  # 1000000000

# Serialize response
response = UserResponse(id=1, email=request.email, website=request.website)
json_bytes = msgspec.json.encode(response, enc_hook=enc_hook)
print(json_bytes)
# b'{"id":1,"email":"user@example.com","website":"https://example.com"}'
```

### Configuration Files with Validation

```python
import msgspec
from msgspec_ext import IPv4Address, PositiveInt, PostgresDsn, ByteSize, dec_hook

class ServerConfig(msgspec.Struct):
    host: IPv4Address
    port: PositiveInt
    database_url: PostgresDsn
    max_upload: ByteSize
    workers: PositiveInt = 4

# Load from JSON config file
with open("config.json", "rb") as f:
    config = msgspec.json.decode(f.read(), type=ServerConfig, dec_hook=dec_hook)

print(f"Server: {config.host}:{config.port}")
# Server: 192.168.1.50:8080

print(f"Max upload: {int(config.max_upload)} bytes")
# Max upload: 100000000 bytes

print(f"Workers: {config.workers}")
# Workers: 4
```

### Message Queue Data Validation

```python
import msgspec
from msgspec_ext import EmailStr, IPvAnyAddress, FutureDate, dec_hook, enc_hook

class ScheduledTask(msgspec.Struct):
    task_id: str
    notify_email: EmailStr
    target_server: IPvAnyAddress
    execute_at: FutureDate

# Serialize for queue (MessagePack is faster than JSON)
task = ScheduledTask(
    task_id="task-123",
    notify_email=EmailStr("admin@example.com"),
    target_server=IPvAnyAddress("192.168.1.100"),
    execute_at=FutureDate("2025-12-31")
)
msg_bytes = msgspec.msgpack.encode(task, enc_hook=enc_hook)

# Deserialize from queue
received_task = msgspec.msgpack.decode(msg_bytes, type=ScheduledTask, dec_hook=dec_hook)
```

## Advanced Usage

### Environment Variables & .env Files

```python
from msgspec_ext import BaseSettings, SettingsConfigDict

class AppSettings(BaseSettings):
    model_config = SettingsConfigDict(
        env_file=".env",  # Load from .env file
        env_prefix="APP_",  # Prefix for env vars
        env_nested_delimiter="__"  # Nested config separator
    )

    name: str
    debug: bool = False
    port: int = 8000

# Loads from APP_NAME, APP_DEBUG, APP_PORT
settings = AppSettings()
```

**.env file**:
```bash
APP_NAME=my-app
APP_DEBUG=true
APP_PORT=3000
APP_DATABASE__HOST=localhost
APP_DATABASE__PORT=5432
```

### Standalone `load_dotenv`

```python
from msgspec_ext import load_dotenv

# Load .env file into os.environ (does not override existing vars)
load_dotenv()

# Load from a custom path
load_dotenv("config/.env")

# Override existing environment variables
load_dotenv(".env", override=True)

# Custom encoding
load_dotenv(".env", encoding="latin-1")
```

### Nested Configuration

```python
from msgspec_ext import BaseSettings, SettingsConfigDict, PostgresDsn

class DatabaseSettings(BaseSettings):
    host: str = "localhost"
    port: int = 5432
    name: str = "myapp"
    url: PostgresDsn

class AppSettings(BaseSettings):
    model_config = SettingsConfigDict(
        env_file=".env",
        env_nested_delimiter="__"
    )

    name: str = "My App"
    debug: bool = False
    database: DatabaseSettings

# Loads from DATABASE__HOST, DATABASE__PORT, DATABASE__URL, etc.
settings = AppSettings()

print(settings.name)  # My App
print(settings.database.host)  # localhost
print(settings.database.port)  # 5432

# Full nested dump
print(settings.model_dump())
# Output: {
#   'name': 'My App',
#   'debug': False,
#   'database': {
#     'host': 'localhost',
#     'port': 5432,
#     'name': 'myapp',
#     'url': 'postgresql://user:pass@localhost:5432/myapp'
#   }
# }
```

### Secret Masking

```python
from msgspec_ext import BaseSettings, SecretStr

class AppSettings(BaseSettings):
    api_key: SecretStr
    db_password: SecretStr

settings = AppSettings()

print(settings.api_key)  # **********
print(settings.api_key.get_secret_value())  # actual-secret-key

print(settings.model_dump())
# Output: {'api_key': '**********', 'db_password': '**********'}

print(settings.model_dump_json())
# Output: '{"api_key":"**********","db_password":"**********"}'
```

### Storage Size Parsing

```python
from msgspec_ext import BaseSettings, ByteSize

class StorageSettings(BaseSettings):
    max_upload: ByteSize
    cache_limit: ByteSize

# Environment variables:
# MAX_UPLOAD=10MB
# CACHE_LIMIT=1GB

settings = StorageSettings()
print(int(settings.max_upload))  # 10000000 (10 MB in bytes)
print(int(settings.cache_limit))  # 1000000000 (1 GB in bytes)

print(settings.model_dump())
# Output: {'max_upload': 10000000, 'cache_limit': 1000000000}
```

Supported units: `B`, `KB`, `MB`, `GB`, `TB`, `KiB`, `MiB`, `GiB`, `TiB`

### Date Validation

```python
from msgspec_ext import BaseSettings, PastDate, FutureDate
from datetime import date, timedelta

class EventSettings(BaseSettings):
    founding_date: PastDate  # Must be before today
    launch_date: FutureDate  # Must be after today

# Environment variables:
# FOUNDING_DATE=2020-01-01
# LAUNCH_DATE=2025-12-31

settings = EventSettings()
```

### JSON Parsing from Environment

```python
from msgspec_ext import BaseSettings

class AppSettings(BaseSettings):
    # Automatically parse JSON from environment variables
    features: list[str] = ["auth", "api"]
    limits: dict[str, int] = {"requests": 100}
    config: dict[str, any] = {}

# Environment variable:
# FEATURES=["auth","api","payments"]
# LIMITS={"requests":1000,"timeout":30}

settings = AppSettings()
print(settings.features)  # ['auth', 'api', 'payments']
```

## Why Choose msgspec-ext?

msgspec-ext provides a **faster, lighter alternative** to pydantic-settings while offering **more validators** and maintaining a familiar API.

### Performance Comparison

**Cold start** (first load, includes .env parsing):

| Library | Time per load | Speed |
|---------|---------------|-------|
| **msgspec-ext** | **0.353ms** | **7.0x faster** ⚡ |
| pydantic-settings | 2.47ms | Baseline |

**Warm (cached)** (repeated loads in long-running applications):

| Library | Time per load | Speed |
|---------|---------------|-------|
| **msgspec-ext** | **0.011ms** | **169x faster** ⚡ |
| pydantic-settings | 1.86ms | Baseline |

> *Benchmarks run on Google Colab. Includes .env parsing, environment variable loading, type validation, and nested configuration. Run `benchmark/benchmark_cold_warm.py` to reproduce.*

### Key Advantages

| Feature | msgspec-ext | pydantic-settings |
|---------|------------|-------------------|
| **Cold start** | **7.0x faster** ⚡ | Baseline |
| **Warm (cached)** | **169x faster** ⚡ | Baseline |
| **Validators** | **26 built-in** | ~15 |
| **Package size** | **0.49 MB** | 1.95 MB |
| **Dependencies** | **1 (msgspec only)** | 5+ |
| .env support | ✅ Built-in fast parser | ✅ Via python-dotenv |
| Type validation | ✅ msgspec C backend | ✅ Pydantic |
| Advanced caching | ✅ 169x faster | ❌ |
| Nested config | ✅ | ✅ |
| JSON Schema | ✅ | ✅ |

### How is it so fast?

msgspec-ext achieves exceptional performance through:

1. **Bulk validation**: Validates all fields at once in C (via msgspec), not one-by-one in Python
2. **Custom .env parser**: Built-in fast parser with zero external dependencies (117.5x faster than pydantic)
3. **Smart caching**: Caches .env files, field mappings, and type information - subsequent loads are 169x faster
4. **Zero overhead**: Fast paths for common types with minimal Python code

This means:
- 🚀 **CLI tools** - 7.0x faster startup every invocation
- ⚡ **Serverless functions** - Lower cold start latency
- 🔄 **Long-running apps** - Reloading settings takes only 11 microseconds after first load!

## Examples

Check out the `examples/` directory for comprehensive examples:

- `01_basic_usage.py` - Getting started with BaseSettings
- `02_env_prefix.py` - Using environment variable prefixes
- `03_dotenv_file.py` - Loading from .env files
- `04_advanced_types.py` - Optional, lists, dicts, JSON parsing
- `05_serialization.py` - model_dump(), model_dump_json(), schema()
- `06_validators.py` - String, numeric, path, and database validators (17 types)
- `07_advanced_validators.py` - Network, storage, and date validators (8 types)

## Contributing

We welcome contributions! Please see [CONTRIBUTING.md](CONTRIBUTING.md) for guidelines.

## License

MIT License - see [LICENSE](LICENSE) file for details.

## Acknowledgments

Built on top of the amazing [msgspec](https://github.com/jcrist/msgspec) library by [@jcrist](https://github.com/jcrist).
