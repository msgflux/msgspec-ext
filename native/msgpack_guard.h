#include <Python.h>
#include <stdint.h>
#include <string.h>
typedef struct {
  const unsigned char *p;
  size_t left;
} FrameReader;
// Never advance past the end, even for forged 32-bit lengths.
static int frame_take(FrameReader *r, size_t n) {
  if (n > r->left)
    return 0;
  r->p += n;
  r->left -= n;
  return 1;
}
// MessagePack stores lengths in network order.
static int frame_length(FrameReader *r, unsigned width, uint32_t *n) {
  const unsigned char *s = r->p;
  if (!frame_take(r, width))
    return 0;
  *n = 0;
  for (unsigned i = 0; i < width; i++)
    *n = (*n << 8) | s[i];
  return 1;
}
// An ASCII subset lets us prove UTF-8 validity without allocating text.
static int frame_ascii(const unsigned char *s, size_t n) {
  unsigned char mask = 0;
  for (size_t i = 0; i < n; i++)
    mask |= s[i];
  return mask < 128;
}
// RFC 3629. Restrict the second byte to exclude overlong encodings,
// UTF-16 surrogates and code points beyond U+10FFFF.
static int frame_utf8(const unsigned char *s, size_t n) {
  if (frame_ascii(s, n))
    return 1;
  for (size_t i = 0; i < n;) {
    unsigned lead = s[i++];
    if (lead < 0x80)
      continue;
    if (lead < 0xc2 || lead > 0xf4)
      return 0;
    unsigned extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
    if (n - i < extra)
      return 0;
    unsigned next = s[i];
    if ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
        (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90))
      return 0;
    for (unsigned j = 0; j < extra; j++)
      if ((s[i++] & 0xc0) != 0x80)
        return 0;
  }
  return 1;
}
// No extensions or binary strings. Map keys must always be strings.
static int frame_value(FrameReader *r, unsigned depth, int key) {
  if (!r->left || depth > 32)
    return 0;
  unsigned t = *r->p;
  frame_take(r, 1);
  uint32_t n;
  if ((t & 0xe0) == 0xa0 || (t >= 0xd9 && t <= 0xdb)) {
    if (t < 0xc0)
      n = t & 31;
    else if (!frame_length(r, 1u << (t - 0xd9), &n))
      return 0;
    const unsigned char *s = r->p;
    return frame_take(r, n) && frame_utf8(s, n);
  }
  if (key)
    return 0;
  if (t <= 127 || t >= 224 || t == 0xc0 || t == 0xc2 || t == 0xc3)
    return 1;
  if (t >= 0xcc && t <= 0xd3)
    return frame_take(r, 1u << ((t - 0xcc) & 3));
  if (t == 0xcb || t == 0xca) {
    const unsigned char *s = r->p;
    if (!frame_take(r, t == 0xcb ? 8 : 4))
      return 0;
    // All-one IEEE exponent denotes an infinity or NaN.
    unsigned mask = t == 0xcb ? 0x7ff0 : 0x7f80;
    return (((s[0] << 8) | s[1]) & mask) != mask;
  }
  // fixmap, fixarray, array16/32 and map16/32.
  int map = (t & 0xf0) == 0x80 || t == 0xde || t == 0xdf;
  if (t >= 0x80 && t <= 0x9f)
    n = t & 15;
  else if (t >= 0xdc && t <= 0xdf) {
    if (!frame_length(r, (t & 1) ? 4 : 2, &n))
      return 0;
  } else
    return 0;
  if (n > r->left)
    return 0;
  for (uint32_t i = 0; i < n; i++) {
    if (map && !frame_value(r, depth + 1, 1))
      return 0;
    if (!frame_value(r, depth + 1, 0))
      return 0;
  }
  return 1;
}
// Accept only the compact [positive-fixint tag, map] envelope.
static int frame_tag(PyObject *value) {
  if (!PyLong_CheckExact(value))
    return -1;
  int overflow = 0;
  long tag = PyLong_AsLongAndOverflow(value, &overflow);
  return overflow || tag < 0 || tag > 127 ? -1 : (int)tag;
}

static int frame_map(PyObject *b, int tag) {
  if (!PyBytes_CheckExact(b))
    return 0;
  FrameReader r = {(const unsigned char *)PyBytes_AS_STRING(b),
                   (size_t)PyBytes_GET_SIZE(b)};
  if (r.left < 3 || r.p[0] != 0x92 || r.p[1] != tag)
    return 0;
  unsigned m = r.p[2];
  if ((m & 0xf0) != 0x80 && m != 0xde && m != 0xdf)
    return 0;
  frame_take(&r, 2);
  return frame_value(&r, 0, 0) && r.left == 0;
}

// False always delegates to the application's normal decoder.
static PyObject *msgpack_map(PyObject *self, PyObject *const *args,
                             Py_ssize_t argc) {
  if (argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected data and tag");
  int tag = frame_tag(args[1]);
  return PyBool_FromLong(tag >= 0 && frame_map(args[0], tag));
}

typedef struct {
  PyObject *records, *field, *size_of, *items;
  Py_ssize_t remaining, overhead;
} MapCapture;

static int charge_size(MapCapture *capture, PyObject *obj) {
  PyObject *size = PyObject_CallOneArg(capture->size_of, obj);
  if (!size)
    return -1;
  Py_ssize_t cost = PyLong_AsSsize_t(size);
  Py_DECREF(size);
  if (cost < 0) {
    if (!PyErr_Occurred())
      PyErr_SetString(PyExc_ValueError, "negative object size");
    return -1;
  }
  capture->remaining = cost >= capture->remaining ? 0 : capture->remaining - cost;
  return 0;
}

static int capture_map(MapCapture *c, Py_ssize_t index, PyObject *data) {
  PyObject *record = PyTuple_GET_ITEM(c->records, index);
  if (!PyDict_CheckExact(record) || c->overhead >= c->remaining)
    goto discard;
  PyObject *id = PyDict_GetItemWithError(record, c->field);
  if (!id && PyErr_Occurred())
    return -1;
  if (!id || !PyUnicode_Check(id) || !PyUnicode_GET_LENGTH(id))
    goto discard;
  // Size callbacks may mutate the original record.
  Py_INCREF(id);
  c->remaining -= c->overhead;
  if (charge_size(c, data) < 0 || charge_size(c, id) < 0) {
    Py_DECREF(id);
    return -1;
  }
  if (!c->remaining) {
    Py_DECREF(id);
    goto discard;
  }
  PyObject *item = PyTuple_Pack(3, data, id, Py_True);
  Py_DECREF(id);
  if (!item)
    return -1;
  // SQLite can return positions out of order. Never expose uninitialized slots.
  while (PyList_GET_SIZE(c->items) < index) {
    if (PyList_Append(c->items, Py_None) < 0) {
      Py_DECREF(item);
      return -1;
    }
  }
  if (PyList_GET_SIZE(c->items) == index) {
    int rc = PyList_Append(c->items, item);
    Py_DECREF(item);
    return rc;
  }
  return PyList_SetItem(c->items, index, item);
discard:
  c->remaining = 0;
  Py_CLEAR(c->items);
  return 0;
}

// Consume a bounded batch without building a list of payloads. Fetch the
// next row before releasing the previous one, as in a Python unpacking loop.
static PyObject *scan_maps(PyObject *const *args, Py_ssize_t count,
                           MapCapture *capture) {
  int tag = frame_tag(args[2]);
  if (tag < 0)
    return PyErr_Format(PyExc_ValueError, "expected a tag from 0 to 127");
  PyObject *it = PyObject_GetIter(args[0]);
  if (it == NULL)
    return NULL;
  unsigned char *seen = PyMem_Calloc((size_t)count, 1);
  PyObject *row = NULL, *result = NULL;
  if (seen == NULL) {
    Py_DECREF(it);
    return PyErr_NoMemory();
  }
  while (1) {
    PyObject *next = PyIter_Next(it);
    if (next == NULL) {
      if (PyErr_Occurred())
        goto done;
      break;
    }
    Py_XSETREF(row, next);
    if (!PyTuple_CheckExact(row) || PyTuple_GET_SIZE(row) != 2 ||
        !PyLong_CheckExact(PyTuple_GET_ITEM(row, 0))) {
      PyErr_SetString(PyExc_TypeError, "expected an (index, payload) tuple");
      goto done;
    }
    PyObject *key = PyTuple_GET_ITEM(row, 0);
    Py_ssize_t index = PyLong_AsSsize_t(key);
    if (index < 0 || index >= count) {
      if (!PyErr_Occurred())
        PyErr_SetString(PyExc_IndexError, "row index outside batch");
      goto done;
    }
    PyObject *data = PyTuple_GET_ITEM(row, 1);
    if (!frame_map(data, tag)) {
      PyObject *valid = PyObject_CallFunctionObjArgs(args[3], key, data, NULL);
      if (valid == NULL)
        goto done;
      int accepted = valid == Py_True;
      Py_DECREF(valid);
      if (!accepted) {
        PyErr_SetString(PyExc_ValueError, "validator must return True");
        goto done;
      }
    }
    if (capture && capture->remaining) {
      if (seen[index]) {
        capture->remaining = 0;
        Py_CLEAR(capture->items);
      } else if (capture_map(capture, index, data) < 0)
        goto done;
    }
    seen[index] = 1;
  }
  unsigned char *gap = memchr(seen, 0, (size_t)count);
  result = gap ? PyLong_FromSsize_t(gap - seen) : Py_NewRef(Py_None);
done:
  PyMem_Free(seen);
  Py_XDECREF(row);
  Py_DECREF(it);
  return result;
}

static PyObject *validate_indexed_maps(PyObject *self, PyObject *const *args,
                                        Py_ssize_t argc) {
  if (argc != 4 || !PyLong_CheckExact(args[1]) || !PyCallable_Check(args[3]))
    return PyErr_Format(PyExc_TypeError, "expected rows, count, tag and validator");
  Py_ssize_t count = PyLong_AsSsize_t(args[1]);
  if (count < 0) {
    if (PyErr_Occurred())
      return NULL;
    return PyErr_Format(PyExc_ValueError, "negative row count");
  }
  return scan_maps(args, count, NULL);
}

static PyObject *capture_indexed_maps(PyObject *self, PyObject *const *args,
                                      Py_ssize_t argc) {
  if (argc != 7 || !(PyList_CheckExact(args[1]) || PyTuple_CheckExact(args[1])) ||
      !PyCallable_Check(args[3]) || !PyUnicode_CheckExact(args[4]) ||
      !PyLong_CheckExact(args[5]) || !PyLong_CheckExact(args[6]))
    return PyErr_Format(PyExc_TypeError, "invalid capture arguments");
  MapCapture c = {0};
  c.field = args[4];
  c.remaining = PyLong_AsSsize_t(args[5]);
  if (PyErr_Occurred())
    return NULL;
  c.overhead = PyLong_AsSsize_t(args[6]);
  if (PyErr_Occurred())
    return NULL;
  if (c.remaining < 0 || c.overhead < 0)
    return PyErr_Format(PyExc_ValueError, "negative budget or overhead");
  c.size_of = PySys_GetObject("getsizeof");
  if (!c.size_of)
    return PyErr_Format(PyExc_RuntimeError, "sys.getsizeof unavailable");
  Py_INCREF(c.size_of);
  PyObject *result = NULL;
  c.records = PySequence_Tuple(args[1]);
  if (!c.records)
    goto done;
  c.items = PyList_New(0);
  if (!c.items)
    goto done;
  PyObject *gap = scan_maps(args, PyTuple_GET_SIZE(c.records), &c);
  if (gap) {
    if (gap != Py_None)
      c.remaining = 0;
    result = Py_BuildValue("(OnO)", gap, c.remaining,
                           c.remaining ? c.items : Py_None);
    Py_DECREF(gap);
  }
done:
  Py_XDECREF(c.items);
  Py_XDECREF(c.records);
  Py_DECREF(c.size_of);
  return result;
}
