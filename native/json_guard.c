#include <Python.h>
#include <math.h>
#define LIMIT 64
#define WALK_BUDGET 65536
#define MATCH_LIMIT 64
#ifdef Py_GIL_DISABLED
#error "json_guard requires a GIL-enabled CPython"
#endif

/* GIL held throughout. No user code, conversions or allocations in the walk. */
static int walk(PyObject *v, PyObject **path, int *budget, int depth,
                Py_ssize_t low, Py_ssize_t high) {
  if (--*budget < 0)
    return 0;
  if (PyUnicode_CheckExact(v)) {
    Py_ssize_t n = PyUnicode_GET_LENGTH(v);
    return n < low || n > high || PyUnicode_IS_ASCII(v);
  }
  if (v == Py_None || PyBool_Check(v) || PyLong_CheckExact(v))
    return 1;
  if (PyFloat_CheckExact(v))
    return isfinite(PyFloat_AS_DOUBLE(v));
  if (depth == LIMIT || (!PyList_CheckExact(v) && !PyDict_CheckExact(v)))
    return 0;
  for (int i = 0; i < depth; i++)
    if (path[i] == v)
      return 0;
  path[depth] = v;
  if (PyList_CheckExact(v)) {
    for (Py_ssize_t i = 0; i < PyList_GET_SIZE(v); i++)
      if (!walk(PyList_GET_ITEM(v, i), path, budget, depth + 1, low, high))
        return 0;
  } else {
    Py_ssize_t pos = 0;
    PyObject *key, *value;
    while (PyDict_Next(v, &pos, &key, &value))
      if (!PyUnicode_CheckExact(key) ||
          !walk(value, path, budget, depth + 1, low, high))
        return 0;
  }
  return 1;
}

static PyObject *eligible(PyObject *self, PyObject *const *args, Py_ssize_t n) {
  if (n != 3)
    return PyErr_Format(PyExc_TypeError, "expected value, low, high");
  Py_ssize_t low = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return NULL;
  Py_ssize_t high = PyLong_AsSsize_t(args[2]);
  if (PyErr_Occurred())
    return NULL;
  PyObject *path[LIMIT];
  int budget = WALK_BUDGET;
  return PyBool_FromLong(walk(args[0], path, &budget, 0, low, high));
}

static PyObject *eligible_text_indices(PyObject *self, PyObject *const *args,
                                       Py_ssize_t argc) {
  if (argc != 4 || !PyUnicode_CheckExact(args[1]) ||
      !PyUnicode_CheckExact(args[2]) || !PyLong_CheckExact(args[3]))
    return PyErr_Format(PyExc_TypeError,
                        "expected value, collection, field and minimum");
  Py_ssize_t minimum = PyLong_AsSsize_t(args[3]);
  if (PyErr_Occurred())
    return NULL;
  if (minimum < 0)
    return PyErr_Format(PyExc_ValueError, "minimum must be nonnegative");
  if (!PyDict_CheckExact(args[0]))
    Py_RETURN_NONE;
  PyObject *path[LIMIT];
  int budget = WALK_BUDGET;
  if (!walk(args[0], path, &budget, 0, 1, 0))
    Py_RETURN_NONE;

  /* All keys are now known to be exact strings. No Python callbacks or
     allocations while holding borrowed pointers into the validated tree. */
  PyObject *records = PyDict_GetItemWithError(args[0], args[1]);
  if (!records && PyErr_Occurred())
    return NULL;
  Py_ssize_t size = records && PyList_CheckExact(records)
                        ? PyList_GET_SIZE(records)
                        : 0;
  Py_ssize_t positions[MATCH_LIMIT], count = 0;
  for (Py_ssize_t i = 0; i < size; i++) {
    PyObject *record = PyList_GET_ITEM(records, i);
    if (!PyDict_CheckExact(record))
      continue;
    PyObject *value = PyDict_GetItemWithError(record, args[2]);
    if (!value && PyErr_Occurred())
      return NULL;
    if (value && PyUnicode_CheckExact(value) &&
        PyUnicode_GET_LENGTH(value) >= minimum) {
      if (count == MATCH_LIMIT)
        Py_RETURN_NONE;
      positions[count++] = i;
    }
  }
  PyObject *result = PyTuple_New(count);
  if (result == NULL)
    return NULL;
  for (Py_ssize_t i = 0; i < count; i++) {
    PyObject *position = PyLong_FromSsize_t(positions[i]);
    if (position == NULL) {
      Py_DECREF(result);
      return NULL;
    }
    PyTuple_SET_ITEM(result, i, position);
  }
  return result;
}

/* Trusted compact encoder output only. Locate a top-level string member from
   the right. Do not match object keys within arrays or nested objects. */
static Py_ssize_t opening(const char *s, Py_ssize_t i) {
  while (--i >= 0) {
    const char *quote = memrchr(s, '"', i + 1);
    if (!quote)
      return -1;
    i = quote - s;
    Py_ssize_t j = i;
    while (j && s[j - 1] == '\\')
      --j;
    if ((i - j) % 2 == 0)
      return i;
    i = j;
  }
  return -1;
}

static PyObject *omit_string(PyObject *self, PyObject *const *args,
                             Py_ssize_t argc) {
  if (argc != 2 || !PyByteArray_CheckExact(args[0]) ||
      !PyBytes_CheckExact(args[1]))
    return PyErr_Format(PyExc_TypeError,
                        "expected bytearray and encoded bytes key");
  PyObject *b = args[0];
  if (((PyByteArrayObject *)b)->ob_exports)
    Py_RETURN_FALSE;
  char *s = PyByteArray_AS_STRING(b);
  const char *key = PyBytes_AS_STRING(args[1]);
  Py_ssize_t size = PyBytes_GET_SIZE(args[1]);
  Py_ssize_t n = PyByteArray_GET_SIZE(b), depth = 0;
  if (n < 2 || s[0] != '{' || s[n - 1] != '}' || size < 2 || size > n - 5)
    Py_RETURN_FALSE;
  for (Py_ssize_t i = n - 2; i > 0; i--) {
    if (s[i] == '}' || s[i] == ']')
      depth++;
    else if (s[i] == '{' || s[i] == '[') {
      if (!depth)
        Py_RETURN_FALSE;
      depth--;
    } else if (s[i] == '"') {
      Py_ssize_t end = i + 1;
      i = opening(s, i);
      if (i < 1)
        Py_RETURN_FALSE;
      if (depth || i < size + 2 || s[i - 1] != ':' || s[i - 2] != '"')
        continue;
      // Compare entire tokens, including quotes, to exclude escaped suffixes.
      Py_ssize_t start = opening(s, i - 2);
      if (start < 1)
        Py_RETURN_FALSE;
      if (i - 1 - start != size || memcmp(s + start, key, size))
        continue;
      if (s[start - 1] == ',')
        start--;
      else if (start == 1 && s[end] == ',')
        end++;
      else if (start != 1 || end != n - 1)
        Py_RETURN_FALSE;
      memmove(s + start, s + end, n - end);
      if (PyByteArray_Resize(b, n - (end - start)) < 0)
        return NULL;
      Py_RETURN_TRUE;
    }
  }
  Py_RETURN_FALSE;
}

#include "msgpack_guard.h"

/* For Python snapshots, bytes and non-finite floats can be shared as-is.
   Exact builtins only. Never dispatch to a user iterator or conversion hook. */
static inline int immutable_leaf(PyObject *x) {
  return PyUnicode_CheckExact(x) || x == Py_None || PyBool_Check(x) ||
         PyLong_CheckExact(x) || PyFloat_CheckExact(x) || PyBytes_CheckExact(x);
}
static PyObject *copy_flat(PyObject *self, PyObject *v) {
  if (PyDict_CheckExact(v)) {
    PyObject *key, *value;
    Py_ssize_t pos = 0;
    while (PyDict_Next(v, &pos, &key, &value)) {
      if (!PyUnicode_CheckExact(key) || !immutable_leaf(value))
        Py_RETURN_NONE;
    }
    return PyDict_Copy(v);
  }
  if (PyList_CheckExact(v)) {
    Py_ssize_t n = PyList_GET_SIZE(v);
    for (Py_ssize_t i = 0; i < n; i++)
      if (!immutable_leaf(PyList_GET_ITEM(v, i)))
        Py_RETURN_NONE;
    return PyList_GetSlice(v, 0, n);
  }
  Py_RETURN_NONE;
}

/* Walk exact keys instead of looking up a field through a potentially
   user-defined key's equality method. Return a borrowed nonempty string or NULL to decline. */
static inline PyObject *string_field(PyObject *row, PyObject *name) {
  if (!PyDict_CheckExact(row))
    return NULL;
  Py_ssize_t pos = 0;
  PyObject *key, *value;
  while (PyDict_Next(row, &pos, &key, &value)) {
    if (!PyUnicode_CheckExact(key))
      return NULL;
    if (key == name || PyUnicode_Compare(key, name) == 0)
      return PyUnicode_CheckExact(value) && PyUnicode_GET_LENGTH(value)
                 ? value
                 : NULL;
  }
  return NULL;
}

static PyObject *unique_strings(PyObject *self, PyObject *const *args,
                                Py_ssize_t argc) {
  if (argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected records and field");
  if (!PyList_CheckExact(args[0]) || !PyUnicode_CheckExact(args[1]))
    Py_RETURN_FALSE;
  PyObject *seen = PySet_New(NULL);
  if (seen == NULL)
    return NULL;
  Py_ssize_t count = PyList_GET_SIZE(args[0]);
  for (Py_ssize_t i = 0; i < count; i++) {
    PyObject *field = string_field(PyList_GET_ITEM(args[0], i), args[1]);
    if (field == NULL)
      goto decline;
    if (PySet_Add(seen, field) < 0) {
      Py_DECREF(seen);
      return NULL;
    }
    if (PySet_GET_SIZE(seen) != i + 1)
      goto decline;
  }
  Py_DECREF(seen);
  Py_RETURN_TRUE;
decline:
  Py_DECREF(seen);
  Py_RETURN_FALSE;
}

/* Dictionary insertion preserves the first key object and encounter order. */
static PyObject *distinct_strings(PyObject *self, PyObject *const *args,
                                  Py_ssize_t argc) {
  if (argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected records and field");
  if (!PyList_CheckExact(args[0]) || !PyUnicode_CheckExact(args[1]))
    Py_RETURN_NONE;
  PyObject *seen = PyDict_New();
  if (seen == NULL)
    return NULL;
  Py_ssize_t count = PyList_GET_SIZE(args[0]);
  for (Py_ssize_t i = 0; i < count; i++) {
    PyObject *field = string_field(PyList_GET_ITEM(args[0], i), args[1]);
    if (field == NULL) {
      Py_DECREF(seen);
      Py_RETURN_NONE;
    }
    if (PyDict_SetItem(seen, field, Py_None) < 0) {
      Py_DECREF(seen);
      return NULL;
    }
  }
  PyObject *result = PyDict_Keys(seen);
  Py_DECREF(seen);
  return result;
}

/* Exact ASCII strings have immutable one-byte storage identical to UTF-8.
   Each exported buffer keeps this owner alive, including across GIL release. */
typedef struct {
  PyObject_HEAD
  PyObject *text;
} AsciiBuffer;

static int ascii_getbuffer(PyObject *self, Py_buffer *view, int flags) {
  PyObject *text = ((AsciiBuffer *)self)->text;
  return PyBuffer_FillInfo(view, self, PyUnicode_DATA(text),
                           PyUnicode_GET_LENGTH(text), 1, flags);
}

static void ascii_dealloc(PyObject *self) {
  Py_DECREF(((AsciiBuffer *)self)->text);
  PyObject_Del(self);
}

static PyBufferProcs ascii_buffers = {.bf_getbuffer = ascii_getbuffer};
static PyTypeObject AsciiBufferType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "msgspec_ext.json_guard._AsciiBuffer",
    .tp_basicsize = sizeof(AsciiBuffer),
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_as_buffer = &ascii_buffers,
    .tp_dealloc = ascii_dealloc,
};

static PyObject *ascii_buffer(PyObject *self, PyObject *text) {
  if (!PyUnicode_CheckExact(text) || !PyUnicode_IS_ASCII(text))
    Py_RETURN_NONE;
  AsciiBuffer *owner = PyObject_New(AsciiBuffer, &AsciiBufferType);
  if (owner == NULL)
    return NULL;
  owner->text = Py_NewRef(text);
  return (PyObject *)owner;
}

/* Additional UTF-8 bytes for a JSON string with ensure_ascii disabled.
   Control codes use six bytes except the five two-byte short escapes. */
static const unsigned char escape_extra[128] = {
    5, 5, 5, 5, 5, 5, 5, 5, 1, 1, 1, 5, 1, 1, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    ['"'] = 1, ['\\'] = 1,
};

static PyObject *json_string_size(PyObject *self, PyObject *const *args,
                                  Py_ssize_t argc) {
  if (argc != 3 || !PyUnicode_CheckExact(args[0]) ||
      !PyLong_CheckExact(args[1]) || !PyLong_CheckExact(args[2]))
    return PyErr_Format(PyExc_TypeError, "expected text, start and stop");
  Py_ssize_t start = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return NULL;
  Py_ssize_t stop = PyLong_AsSsize_t(args[2]);
  if (PyErr_Occurred())
    return NULL;
  PyObject *text = args[0];
  if (start < 0 || stop < start || stop > PyUnicode_GET_LENGTH(text))
    return PyErr_Format(PyExc_ValueError, "invalid text range");
  if (stop - start > PY_SSIZE_T_MAX / 6)
    return PyErr_Format(PyExc_OverflowError, "text range too large");

  Py_ssize_t size = stop - start;
  if (PyUnicode_IS_ASCII(text)) {
    const Py_UCS1 *data = PyUnicode_1BYTE_DATA(text);
    for (Py_ssize_t i = start; i < stop; i++)
      size += escape_extra[data[i]];
  } else {
    int kind = PyUnicode_KIND(text);
    void *data = PyUnicode_DATA(text);
    for (Py_ssize_t i = start; i < stop; i++) {
      Py_UCS4 c = PyUnicode_READ(kind, data, i);
      if (c >= 0xd800 && c <= 0xdfff)
        Py_RETURN_NONE;
      size += c < 128 ? escape_extra[c] : 1 + (c >= 0x800) + (c >= 0x10000);
    }
  }
  return PyLong_FromSsize_t(size);
}

static PyMethodDef methods[] = {
    {"json_string_size", (PyCFunction)json_string_size, METH_FASTCALL,
     "json_string_size(text, start, stop, /)\n--\n\nCount escaped UTF-8 bytes "
     "excluding quotes, or return None for surrogates."},
    {"ascii_buffer", ascii_buffer, METH_O,
     "ascii_buffer(text, /)\n--\n\nExport exact ASCII strings as read-only "
     "UTF-8 buffers without copying, or return None."},
    {"capture_indexed_maps", (PyCFunction)capture_indexed_maps, METH_FASTCALL,
     "capture_indexed_maps(rows, records, tag, validator, field, budget, overhead, /)\n--\n\n"
     "Validate indexed rows and retain a bounded batch in position order."},
    {"validate_indexed_maps", (PyCFunction)validate_indexed_maps, METH_FASTCALL,
     "validate_indexed_maps(rows, count, tag, validator, /)\n--\n\nValidate tagged map "
     "rows and return the first missing index or None."},
    {"distinct_strings", (PyCFunction)distinct_strings, METH_FASTCALL,
     "distinct_strings(records, field, /)\n--\n\nCollect distinct nonempty "
     "strings in first occurrence order, or return None."},
    {"unique_strings", (PyCFunction)unique_strings, METH_FASTCALL,
     "unique_strings(records, field, /)\n--\n\nCheck for distinct nonempty "
     "strings in one field of a list of dictionaries."},
    {"msgpack_map", (PyCFunction)msgpack_map, METH_FASTCALL,
     "msgpack_map(data, tag, /)\n--\n\nCheck a compact tagged MessagePack map "
     "of JSON values."},
    {"copy_flat", copy_flat, METH_O,
     "copy_flat(value, /)\n--\n\nCopy a flat native dict or list of immutable "
     "leaves, or return None."},
    {"omit_string", (PyCFunction)omit_string, METH_FASTCALL,
     "omit_string(buffer, encoded_key, /)\n--\n\nRemove a top-level string "
     "field from trusted compact JSON in place."},
    {"eligible_text_indices", (PyCFunction)eligible_text_indices, METH_FASTCALL,
     "eligible_text_indices(value, collection, field, minimum, /)\n--\n\n"
     "Validate a plain dictionary and return matching record indices or None."},
    {"eligible", (PyCFunction)eligible, METH_FASTCALL,
     "eligible(value, low, high, /)\n--\n\nCheck native JSON types and exclude "
     "non-ASCII values in the given length range."},
    {NULL}};
static struct PyModuleDef module = {PyModuleDef_HEAD_INIT, "json_guard", NULL,
                                    -1, methods};
PyMODINIT_FUNC PyInit_json_guard(void) {
  if (PyType_Ready(&AsciiBufferType) < 0)
    return NULL;
  return PyModule_Create(&module);
}
