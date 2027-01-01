#include <Python.h>
#include <math.h>
#include <stdint.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__SSE2__) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define HAVE_JSON_AVX2 1
#define JSON_AVX2_MIN_CHARS 256
#endif
#define LIMIT 64
#define WALK_BUDGET 65536
#define TEXT_BUFFER 65536
#define SIZE_SLICE (TEXT_BUFFER / 6)
#define SIZE_STEPS 4096
#define MATCH_LIMIT 64
#include "guard_reads.h"
#if PY_VERSION_HEX < 0x030d0000
#define Py_BEGIN_CRITICAL_SECTION(obj) {
#define Py_END_CRITICAL_SECTION() }
#endif

/* Exact builtins only. No conversions or calls to user-defined methods. */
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
  READ_VIEW(node, v, *budget, 0);
  if (PyList_CheckExact(v)) {
    for (Py_ssize_t i = 0; i < VIEW_SIZE(node); i++)
      if (!walk(VIEW_ITEM(node, i), path, budget, depth + 1, low, high))
        return 0;
  } else {
    Py_ssize_t pos = 0;
    PyObject *key, *value;
    while (VIEW_NEXT(node, &pos, &key, &value))
      if (!PyUnicode_CheckExact(key) ||
          !walk(value, path, budget, depth + 1, low, high))
        return 0;
  }
  return 1;
}

/* Unlike eligible(), this search ignores opaque leaves and mapping keys.
   Compare live references only, never hashes, equality or string contents. */
typedef struct {
  PyObject *targets;
  PyObject *path[LIMIT];
  Py_ssize_t shortest;
  uint64_t mask;
  int budget;
} StringSearch;

static int find_strings(PyObject *v, StringSearch *s, int depth) {
  if (--s->budget < 0)
    return 0;
  if (PyUnicode_CheckExact(v)) {
    if (PyUnicode_GET_LENGTH(v) >= s->shortest)
      for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(s->targets); i++)
        if (v == PyTuple_GET_ITEM(s->targets, i))
          s->mask |= UINT64_C(1) << i;
    return 1;
  }
  if (!PyList_CheckExact(v) && !PyDict_CheckExact(v))
    return 1;
  if (depth == LIMIT)
    return 0;
  for (int i = 0; i < depth; i++)
    if (s->path[i] == v)
      return 0;
  s->path[depth] = v;
  READ_VIEW(node, v, s->budget, 0);
  if (PyList_CheckExact(v)) {
    for (Py_ssize_t i = 0; i < VIEW_SIZE(node); i++)
      if (!find_strings(VIEW_ITEM(node, i), s, depth + 1))
        return 0;
  } else {
    Py_ssize_t pos = 0;
    PyObject *key, *value;
    while (VIEW_NEXT(node, &pos, &key, &value))
      if (!find_strings(value, s, depth + 1))
        return 0;
  }
  return 1;
}

static PyObject *string_identity_mask(PyObject *self, PyObject *const *args,
                                      Py_ssize_t n) {
  if (n != 2)
    return PyErr_Format(PyExc_TypeError, "expected value, targets");
  if (!PyTuple_CheckExact(args[1]) || PyTuple_GET_SIZE(args[1]) > 64)
    Py_RETURN_NONE;
  StringSearch s = {.targets = args[1], .shortest = PY_SSIZE_T_MAX,
                    .budget = WALK_BUDGET};
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(s.targets); i++) {
    PyObject *text = PyTuple_GET_ITEM(s.targets, i);
    if (!PyUnicode_CheckExact(text))
      Py_RETURN_NONE;
    if (PyUnicode_GET_LENGTH(text) < s.shortest)
      s.shortest = PyUnicode_GET_LENGTH(text);
  }
  if (!find_strings(args[0], &s, 0))
    Py_RETURN_NONE;
  return PyLong_FromUnsignedLongLong(s.mask);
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

  OWNED PyObject *root = record_view(args[0]);
  if (!root)
    return NULL;
  if (!PyDict_CheckExact(root))
    Py_RETURN_NONE;
  PyObject *records = PyDict_GetItemWithError(root, args[1]);
  if (!records && PyErr_Occurred())
    return NULL;
  Py_ssize_t size = records && PyList_CheckExact(records)
                        ? PyList_GET_SIZE(records)
                        : 0;
  Py_ssize_t positions[MATCH_LIMIT], count = 0;
  for (Py_ssize_t i = 0; i < size; i++) {
    OWNED PyObject *record = record_at(records, i);
    if (!record)
      return NULL;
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

static PyObject *omit_locked(PyObject *const *args) {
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

static PyObject *omit_string(PyObject *self, PyObject *const *args,
                             Py_ssize_t argc) {
  if (argc != 2 || !PyByteArray_CheckExact(args[0]) ||
      !PyBytes_CheckExact(args[1]))
    return PyErr_Format(PyExc_TypeError,
                        "expected bytearray and encoded bytes key");
  PyObject *result;
  Py_BEGIN_CRITICAL_SECTION(args[0]);
  result = omit_locked(args);
  Py_END_CRITICAL_SECTION();
  return result;
}

#include "msgpack_guard.h"

/* For Python snapshots, bytes and non-finite floats can be shared as-is.
   Exact builtins only. Never dispatch to a user iterator or conversion hook. */
static inline int immutable_leaf(PyObject *x) {
  return PyUnicode_CheckExact(x) || x == Py_None || PyBool_Check(x) ||
         PyLong_CheckExact(x) || PyFloat_CheckExact(x) || PyBytes_CheckExact(x);
}
/* The alias table must retain identities even after leaving a sibling. */
#define INLINE_SLOTS 32
typedef struct {
  PyObject **slots;
  size_t capacity, used;
  int budget;
} TreeGuard;

static size_t tree_slot(PyObject **slots, size_t capacity, PyObject *v) {
  uintptr_t key = (uintptr_t)v >> 3;
  size_t mask = capacity - 1;
  size_t i = (key ^ (key >> 11) ^ (key >> 23)) & mask;
  while (slots[i] && slots[i] != v)
    i = (i + 1) & mask;
  return i;
}

/* 1 inserted, 0 duplicate, -1 inconclusive. */
static int tree_guard_insert(TreeGuard *s, PyObject *v) {
  if (s->used == s->capacity / 2) {
    size_t capacity = s->capacity * 2;
    PyObject **slots = PyMem_Calloc(capacity, sizeof(*slots));
    if (!slots)
      return -1;
    for (size_t i = 0; i < s->capacity; i++) {
      PyObject *entry = s->slots[i];
      if (entry)
        slots[tree_slot(slots, capacity, entry)] = entry;
    }
    if (s->capacity != INLINE_SLOTS)
      PyMem_Free(s->slots);
    s->slots = slots;
    s->capacity = capacity;
  }
  size_t pos = tree_slot(s->slots, s->capacity, v);
  if (s->slots[pos])
    return 0;
#ifdef Py_GIL_DISABLED
  Py_INCREF(v);
#endif
  s->slots[pos] = v;
  s->used++;
  return 1;
}

static void tree_guard_release(TreeGuard *guard) {
#ifdef Py_GIL_DISABLED
  for (size_t i = 0; i < guard->capacity; i++)
    Py_XDECREF(guard->slots[i]);
#endif
  if (guard->capacity != INLINE_SLOTS)
    PyMem_Free(guard->slots);
}

/* 1 verified, 0 invalid, -1 inconclusive. */
static int tree_walk(TreeGuard *s, PyObject *v, int depth) {
  if (--s->budget < 0)
    return -1;
  if (immutable_leaf(v))
    return 1;
  if (!PyList_CheckExact(v) && !PyDict_CheckExact(v))
    return 0;
  if (depth == LIMIT)
    return -1;
  int inserted = tree_guard_insert(s, v);
  if (inserted <= 0)
    return inserted;
  READ_VIEW(node, v, s->budget, -1);
  if (PyList_CheckExact(v)) {
    for (Py_ssize_t i = 0; i < VIEW_SIZE(node); i++) {
      int result = tree_walk(s, VIEW_ITEM(node, i), depth + 1);
      if (result != 1)
        return result;
    }
  } else {
    PyObject *key, *child;
    Py_ssize_t offset = 0;
    while (VIEW_NEXT(node, &offset, &key, &child)) {
      if (!PyUnicode_CheckExact(key))
        return 0;
      int result = tree_walk(s, child, depth + 1);
      if (result != 1)
        return result;
    }
  }
  return 1;
}

static PyObject *is_plain_tree(PyObject *self, PyObject *v) {
  PyObject *slots[INLINE_SLOTS] = {0};
  TreeGuard guard = {slots, INLINE_SLOTS, 0, WALK_BUDGET};
  int result = tree_walk(&guard, v, 0);
  tree_guard_release(&guard);
  if (result < 0)
    Py_RETURN_NONE;
  return PyBool_FromLong(result);
}

/* Copy an alias-free exact builtin tree in one traversal. The tree guard
   rejects repeated mutable containers and cycles; immutable leaves are shared
   by identity. Returns None for unsupported or inconclusive input. */
static int copy_plain_value(PyObject *v, TreeGuard *g, int depth, PyObject **out) {
  if (--g->budget < 0)
    return 0;
  if (immutable_leaf(v)) {
    *out = Py_NewRef(v);
    return 1;
  }
  if ((!PyList_CheckExact(v) && !PyDict_CheckExact(v)) || depth == LIMIT)
    return 0;
  int inserted = tree_guard_insert(g, v);
  if (inserted != 1)
    return inserted < 0 ? -1 : 0;
  READ_VIEW(node, v, g->budget, 0);
  if (PyList_CheckExact(v)) {
    Py_ssize_t n = VIEW_SIZE(node);
    PyObject *copy = PyList_New(n);
    if (!copy)
      return -1;
    for (Py_ssize_t i = 0; i < n; i++) {
      if (i >= VIEW_SIZE(node)) {
        Py_DECREF(copy);
        return 0;
      }
      PyObject *child = VIEW_ITEM(node, i);
      Py_INCREF(child);
      PyObject *child_copy = NULL;
      int result = copy_plain_value(child, g, depth + 1, &child_copy);
      Py_DECREF(child);
      if (result != 1) {
        Py_XDECREF(child_copy);
        Py_DECREF(copy);
        return result;
      }
      if (i >= VIEW_SIZE(node) || VIEW_ITEM(node, i) != child) {
        Py_DECREF(child_copy);
        Py_DECREF(copy);
        return 0;
      }
      PyList_SET_ITEM(copy, i, child_copy);
    }
    if (VIEW_SIZE(node) != n) {
      Py_DECREF(copy);
      return 0;
    }
    *out = copy;
    return 1;
  }
  Py_ssize_t n = VIEW_SIZE(node);
  PyObject *copy = PyDict_New();
  if (!copy)
    return -1;
  PyObject *key, *value;
  Py_ssize_t pos = 0, count = 0;
  while (count < n && VIEW_NEXT(node, &pos, &key, &value)) {
    count++;
    if (!PyUnicode_CheckExact(key)) {
      Py_DECREF(copy);
      return 0;
    }
    Py_INCREF(key);
    Py_INCREF(value);
    PyObject *value_copy = NULL;
    int result = copy_plain_value(value, g, depth + 1, &value_copy);
    if (result != 1) {
      Py_DECREF(key);
      Py_DECREF(value);
      Py_XDECREF(value_copy);
      Py_DECREF(copy);
      return result;
    }
    int set = PyDict_SetItem(copy, key, value_copy);
    Py_DECREF(key);
    Py_DECREF(value);
    Py_DECREF(value_copy);
    if (set < 0) {
      Py_DECREF(copy);
      return -1;
    }
  }
  if (count != n || VIEW_SIZE(node) != n) {
    Py_DECREF(copy);
    return 0;
  }
  *out = copy;
  return 1;
}

static PyObject *copy_plain_tree(PyObject *self, PyObject *v) {
  PyObject *slots[INLINE_SLOTS] = {0};
  TreeGuard guard = {slots, INLINE_SLOTS, 0, WALK_BUDGET};
  Py_INCREF(v);
  PyObject *result = NULL;
  int status = copy_plain_value(v, &guard, 0, &result);
  Py_DECREF(v);
  tree_guard_release(&guard);
  if (status < 0) {
    Py_XDECREF(result);
    return NULL;
  }
  if (status == 0) {
    Py_XDECREF(result);
    Py_RETURN_NONE;
  }
  return result;
}

/* Exact structural/identity comparison matching history_copy.same_history_copy.
   Leaves must be the same object; dicts keep insertion order and exact keys. */
#define SAME_TREE_LIMIT 900
static int same_plain_value(PyObject *a, PyObject *b, int depth, int *budget,
                            int remaining) {
  if (depth > SAME_TREE_LIMIT || --*budget < 0)
    return 0;
  PyTypeObject *ta = Py_TYPE(a), *tb = Py_TYPE(b);
  if (ta != tb)
    return 0;
  if (ta != &PyList_Type && ta != &PyDict_Type)
    return a == b && immutable_leaf(a);
  READ_VIEW(left, a, remaining, 0);
  READ_VIEW(right, b, remaining, 0);
#ifdef Py_GIL_DISABLED
  /* Bound simultaneous snapshots even for wide self-referential inputs. */
  remaining -= (int)VIEW_SIZE(left);
#endif
  if (ta == &PyList_Type) {
    Py_ssize_t n = VIEW_SIZE(left);
    if (n != VIEW_SIZE(right))
      return 0;
    for (Py_ssize_t i = 0; i < n; i++)
      if (!same_plain_value(VIEW_ITEM(left, i), VIEW_ITEM(right, i),
                            depth + 1, budget, remaining))
        return 0;
    return 1;
  }
  else {
    Py_ssize_t n = VIEW_SIZE(left);
    if (n != VIEW_SIZE(right))
      return 0;
    PyObject *ka, *va, *kb, *vb;
    Py_ssize_t posa = 0, posb = 0;
    for (Py_ssize_t i = 0; i < n; i++) {
      if (!VIEW_NEXT(left, &posa, &ka, &va) ||
          !VIEW_NEXT(right, &posb, &kb, &vb))
        return 0;
      if (!PyUnicode_CheckExact(ka) || !PyUnicode_CheckExact(kb) ||
          PyUnicode_Compare(ka, kb) != 0)
        return 0;
      if (va == vb && PyUnicode_CheckExact(va)) {
        // Skipping recursion still consumes one visited value.
        if (--*budget < 0)
          return 0;
        continue;
      }
      if (!same_plain_value(va, vb, depth + 1, budget, remaining))
        return 0;
    }
    return 1;
  }
}

static PyObject *same_plain_tree(PyObject *self, PyObject *const *args,
                                 Py_ssize_t argc) {
  if (argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected source and copied");
  int budget = WALK_BUDGET;
  return PyBool_FromLong(same_plain_value(args[0], args[1], 0, &budget, WALK_BUDGET));
}

static PyObject *copy_flat(PyObject *self, PyObject *v) {
#ifdef Py_GIL_DISABLED
  // Validate the actual detached container, not a prior version of the input.
  OWNED PyObject *snapshot = PyList_CheckExact(v)
      ? PyList_GetSlice(v, 0, PY_SSIZE_T_MAX) : record_view(v);
  if (!snapshot)
    return NULL;
  v = snapshot;
#endif
  if (PyDict_CheckExact(v)) {
    PyObject *key, *value;
    Py_ssize_t pos = 0;
    while (PyDict_Next(v, &pos, &key, &value)) {
      if (!PyUnicode_CheckExact(key) || !immutable_leaf(value))
        Py_RETURN_NONE;
    }
#ifdef Py_GIL_DISABLED
    return Py_NewRef(v);
#else
    return PyDict_Copy(v);
#endif
  }
  if (PyList_CheckExact(v)) {
    Py_ssize_t n = PyList_GET_SIZE(v);
    for (Py_ssize_t i = 0; i < n; i++)
      if (!immutable_leaf(PyList_GET_ITEM(v, i)))
        Py_RETURN_NONE;
#ifdef Py_GIL_DISABLED
    return Py_NewRef(v);
#else
    return PyList_GetSlice(v, 0, n);
#endif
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
    OWNED PyObject *row = record_at(args[0], i);
    if (!row) {
      Py_DECREF(seen);
      return NULL;
    }
    PyObject *field = string_field(row, args[1]);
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
    OWNED PyObject *row = record_at(args[0], i);
    if (!row) {
      Py_DECREF(seen);
      return NULL;
    }
    PyObject *field = string_field(row, args[1]);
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

static int json_range(PyObject *const *args, Py_ssize_t argc,
                      Py_ssize_t *start, Py_ssize_t *stop) {
  if (argc != 3 || !PyUnicode_CheckExact(args[0]) ||
      !PyLong_CheckExact(args[1]) || !PyLong_CheckExact(args[2])) {
    PyErr_SetString(PyExc_TypeError, "expected text, start and stop");
    return 0;
  }
  *start = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return 0;
  *stop = PyLong_AsSsize_t(args[2]);
  if (PyErr_Occurred())
    return 0;
  if (*start < 0 || *stop < *start || *stop > PyUnicode_GET_LENGTH(args[0])) {
    PyErr_SetString(PyExc_ValueError, "invalid text range");
    return 0;
  }
  if (*stop - *start > PY_SSIZE_T_MAX / 6) {
    PyErr_SetString(PyExc_OverflowError, "text range too large");
    return 0;
  }
  return 1;
}

static inline int write_escape(char *out, unsigned char c) {
  static const char short_escape[128] = {
      ['"'] = '"', ['\\'] = '\\', ['\b'] = 'b', ['\f'] = 'f',
      ['\n'] = 'n', ['\r'] = 'r', ['\t'] = 't'};
  static const char hex[] = "0123456789abcdef";
  out[0] = '\\';
  if (short_escape[c]) {
    out[1] = short_escape[c];
    return 2;
  }
  memcpy(out + 1, "u00", 3);
  out[4] = hex[c >> 4];
  out[5] = hex[c & 15];
  return 6;
}

static inline int write_ascii(char *out, unsigned char c) {
  if (!escape_extra[c]) {
    out[0] = c;
    return 1;
  }
  return write_escape(out, c);
}

#if defined(__SSE2__)
/* Saturation maps every non-ASCII code point to a byte outside [32,127].
   The signed comparison below also catches all bytes with their high bit set. */
static inline __m128i narrow16(const void *data, int kind, Py_ssize_t i) {
  if (kind == PyUnicode_1BYTE_KIND)
    return _mm_loadu_si128((const __m128i *)((const Py_UCS1 *)data + i));
  if (kind == PyUnicode_2BYTE_KIND) {
    const Py_UCS2 *p = (const Py_UCS2 *)data + i;
    return _mm_packus_epi16(_mm_loadu_si128((const __m128i *)p),
                            _mm_loadu_si128((const __m128i *)(p + 8)));
  }
  const Py_UCS4 *p = (const Py_UCS4 *)data + i;
  return _mm_packus_epi16(
      _mm_packs_epi32(_mm_loadu_si128((const __m128i *)p),
                      _mm_loadu_si128((const __m128i *)(p + 4))),
      _mm_packs_epi32(_mm_loadu_si128((const __m128i *)(p + 8)),
                      _mm_loadu_si128((const __m128i *)(p + 12))));
}

static inline __m128i special_bytes(__m128i v) {
  return _mm_or_si128(
      _mm_cmplt_epi8(v, _mm_set1_epi8(32)),
      _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('"')),
                   _mm_cmpeq_epi8(v, _mm_set1_epi8('\\'))));
}

/* Short escapes are control codes 8..13 except vertical tab (11).
   Subtracting 8 wraps smaller bytes above the unsigned range 0..5. */
static inline __m128i latin1_extra(__m128i v) {
  __m128i ctrl = _mm_cmpeq_epi8(_mm_min_epu8(v, _mm_set1_epi8(31)), v);
  __m128i offset = _mm_sub_epi8(v, _mm_set1_epi8(8));
  __m128i short_range =
      _mm_cmpeq_epi8(_mm_min_epu8(offset, _mm_set1_epi8(5)), offset);
  __m128i extended = _mm_or_si128(_mm_andnot_si128(short_range, ctrl),
                                 _mm_cmpeq_epi8(v, _mm_set1_epi8(11)));
  return _mm_sub_epi8(_mm_and_si128(extended, _mm_set1_epi8(4)), special_bytes(v));
}

/* Caller supplies at least sixteen writable bytes and advances only past
   literals. Any speculative stores beyond them are overwritten or trimmed. */
static inline int copy_literals(__m128i v, char *out) {
  unsigned mask = _mm_movemask_epi8(special_bytes(v));
  _mm_storeu_si128((__m128i *)out, v);
  return mask ? __builtin_ctz(mask) : 16;
}
#endif

#ifdef HAVE_JSON_AVX2
/* Count escapes and the second UTF-8 byte for Latin-1 in 32 lanes. */
__attribute__((target("avx2")))
static inline __m256i latin1_extra_avx2(__m256i v) {
  __m256i ctrl = _mm256_cmpeq_epi8(_mm256_min_epu8(v, _mm256_set1_epi8(31)), v);
  __m256i offset = _mm256_sub_epi8(v, _mm256_set1_epi8(8));
  __m256i short_range =
      _mm256_cmpeq_epi8(_mm256_min_epu8(offset, _mm256_set1_epi8(5)), offset);
  __m256i extended = _mm256_or_si256(_mm256_andnot_si256(short_range, ctrl),
                                     _mm256_cmpeq_epi8(v, _mm256_set1_epi8(11)));
  __m256i special = _mm256_or_si256(
      _mm256_cmpgt_epi8(_mm256_set1_epi8(32), v),
      _mm256_or_si256(_mm256_cmpeq_epi8(v, _mm256_set1_epi8('"')),
                      _mm256_cmpeq_epi8(v, _mm256_set1_epi8(92))));
  return _mm256_sub_epi8(_mm256_and_si256(extended, _mm256_set1_epi8(4)), special);
}

__attribute__((target("avx2")))
static Py_ssize_t latin1_size_avx2(const Py_UCS1 *data, Py_ssize_t start,
                                 Py_ssize_t stop) {
  const __m256i zero = _mm256_setzero_si256();
  __m256i totals = zero;
  for (; stop - start >= 32; start += 32) {
    __m256i v = _mm256_loadu_si256((const __m256i *)(data + start));
    __m256i extra = latin1_extra_avx2(v);
    totals = _mm256_add_epi64(totals, _mm256_sad_epu8(extra, zero));
  }
  uint64_t lanes[4];
  _mm256_storeu_si256((__m256i *)lanes, totals);
  Py_ssize_t extra = lanes[0] + lanes[1] + lanes[2] + lanes[3];
  for (; start < stop; start++) {
    unsigned c = data[start];
    extra += c < 128 ? escape_extra[c] : 1;
  }
  return extra;
}

/* Keep the ASCII case cheap in mostly ASCII strings stored as UCS-2. */
__attribute__((target("avx2")))
static Py_ssize_t bmp_size_avx2(const Py_UCS2 *data, Py_ssize_t start,
                              Py_ssize_t stop) {
  const __m256i zero = _mm256_setzero_si256();
  const __m256i one = _mm256_set1_epi16(1);
  const __m256i one_byte = _mm256_set1_epi8(1);
  const __m256i cap = _mm256_set1_epi16(255);
  const __m256i threshold = _mm256_set1_epi16(2047);
  const __m256i mask = _mm256_set1_epi16((short)0xf800);
  const __m256i surrogate = _mm256_set1_epi16((short)0xd800);
  __m256i totals = zero;
  for (; stop - start >= 32; start += 32) {
    __m256i a = _mm256_loadu_si256((const __m256i *)(data + start));
    __m256i b = _mm256_loadu_si256((const __m256i *)(data + start + 16));
    /* Signed saturation maps high code points to zero or a high byte. */
    __m256i ascii = _mm256_packus_epi16(a, b);
    if (!_mm256_movemask_epi8(_mm256_cmpgt_epi8(one_byte, ascii))) {
      totals = _mm256_add_epi64(totals, _mm256_sad_epu8(latin1_extra_avx2(ascii), zero));
      continue;
    }
    if (_mm256_movemask_epi8(_mm256_or_si256(
            _mm256_cmpeq_epi16(_mm256_and_si256(a, mask), surrogate),
            _mm256_cmpeq_epi16(_mm256_and_si256(b, mask), surrogate))))
      return -1;
    /* Latin-1 counting covers two bytes. Add one for U+0800 and above. */
    __m256i narrow = _mm256_packus_epi16(_mm256_min_epu16(a, cap),
                                      _mm256_min_epu16(b, cap));
    __m256i short_a = _mm256_cmpeq_epi16(_mm256_subs_epu16(a, threshold), zero);
    __m256i short_b = _mm256_cmpeq_epi16(_mm256_subs_epu16(b, threshold), zero);
    __m256i third = _mm256_packus_epi16(_mm256_andnot_si256(short_a, one),
                                      _mm256_andnot_si256(short_b, one));
    __m256i extra = _mm256_add_epi8(latin1_extra_avx2(narrow), third);
    totals = _mm256_add_epi64(totals, _mm256_sad_epu8(extra, zero));
  }
  uint64_t lanes[4];
  _mm256_storeu_si256((__m256i *)lanes, totals);
  Py_ssize_t extra = lanes[0] + lanes[1] + lanes[2] + lanes[3];
  for (; start < stop; start++) {
    unsigned c = data[start];
    if (c >= 0xd800 && c <= 0xdfff)
      return -1;
    extra += c < 128 ? escape_extra[c] : 1 + (c >= 2048);
  }
  return extra;
}
#endif

static inline int count_extra(Py_UCS4 c, Py_ssize_t *size) {
  if (c >= 0xd800 && c <= 0xdfff)
    return 0;
  *size += c < 128 ? escape_extra[c] : 1 + (c >= 0x800) + (c >= 0x10000);
  return 1;
}

static Py_ssize_t escaped_size(PyObject *text, Py_ssize_t start, Py_ssize_t stop) {
  Py_ssize_t size = stop - start;
#ifdef HAVE_JSON_AVX2
  if (size >= JSON_AVX2_MIN_CHARS && __builtin_cpu_supports("avx2")) {
    if (PyUnicode_KIND(text) == PyUnicode_1BYTE_KIND)
      return size + latin1_size_avx2(PyUnicode_1BYTE_DATA(text), start, stop);
    if (PyUnicode_KIND(text) == PyUnicode_2BYTE_KIND) {
      Py_ssize_t extra = bmp_size_avx2(PyUnicode_2BYTE_DATA(text), start, stop);
      return extra < 0 ? -1 : size + extra;
    }
  }
#endif
#if defined(__SSE2__)
  /* One byte per character has already been counted. */
  int width = PyUnicode_KIND(text);
  const void *src = PyUnicode_DATA(text);
  const __m128i zero = _mm_setzero_si128();
  __m128i totals = zero;
  if (width == PyUnicode_1BYTE_KIND) {
    for (; stop - start >= 16; start += 16) {
      __m128i v = narrow16(src, width, start);
      totals = _mm_add_epi64(totals, _mm_sad_epu8(latin1_extra(v), zero));
    }
  }
  for (; stop - start >= 16; start += 16) {
    __m128i v = narrow16(src, width, start);
    /* Narrowing wide characters can saturate to zero or set the high bit.
       Only lanes in [1, 127] are unambiguous ASCII for wide strings. */
    if (!_mm_movemask_epi8(_mm_cmplt_epi8(v, _mm_set1_epi8(1)))) {
      totals = _mm_add_epi64(totals, _mm_sad_epu8(latin1_extra(v), zero));
      continue;
    }
    unsigned mask = _mm_movemask_epi8(special_bytes(v));
    if (mask == 0xffff)
      break;
    while (mask) {
      Py_UCS4 c = PyUnicode_READ(width, src, start + __builtin_ctz(mask));
      if (!count_extra(c, &size))
        return -1;
      mask &= mask - 1;
    }
  }
  uint64_t lanes[2];
  _mm_storeu_si128((__m128i *)lanes, totals);
  size += lanes[0] + lanes[1];
#endif
  if (PyUnicode_IS_ASCII(text)) {
    const Py_UCS1 *data = PyUnicode_1BYTE_DATA(text);
    for (Py_ssize_t i = start; i < stop; i++)
      size += escape_extra[data[i]];
  } else {
    int kind = PyUnicode_KIND(text);
    void *data = PyUnicode_DATA(text);
    for (Py_ssize_t i = start; i < stop; i++) {
      Py_UCS4 c = PyUnicode_READ(kind, data, i);
      if (!count_extra(c, &size))
        return -1;
    }
  }
  return size;
}

static PyObject *json_string_size(PyObject *self, PyObject *const *args,
                                  Py_ssize_t argc) {
  Py_ssize_t start, stop;
  if (!json_range(args, argc, &start, &stop))
    return NULL;
  PyObject *text = args[0];
  Py_ssize_t size = escaped_size(text, start, stop);
  if (size < 0)
    Py_RETURN_NONE;
  return PyLong_FromSsize_t(size);
}

#include "json_sizes.h"

#define SIZE_TREE_BUDGET (1 << 20)
static int add_json_size(Py_ssize_t *total, Py_ssize_t add) {
  if (add > PY_SSIZE_T_MAX - *total) {
    PyErr_SetString(PyExc_OverflowError, "JSON size exceeds platform limit");
    return 0;
  }
  *total += add;
  return 1;
}

static Py_ssize_t decimal_length(long long value) {
  unsigned long long magnitude =
      value < 0 ? (unsigned long long)(-(value + 1)) + 1 : (unsigned long long)value;
  Py_ssize_t digits = 1;
  while (magnitude >= 10) {
    magnitude /= 10;
    digits++;
  }
  return digits + (value < 0);
}

/* 1 sized, 0 decline, -1 error. Aliases are valid JSON values repeated, but
   cycles and excessive depth/budget decline without running Python hooks. */
static int tree_size_walk(PyObject *v, PyObject **path, int depth, int *budget,
                          Py_ssize_t *total) {
  if (--*budget < 0)
    return 0;
  if (PyUnicode_CheckExact(v)) {
    Py_ssize_t escaped = escaped_size(v, 0, PyUnicode_GET_LENGTH(v));
    if (escaped < 0 || escaped > PY_SSIZE_T_MAX - 2)
      return 0;
    return add_json_size(total, escaped + 2) ? 1 : -1;
  }
  if (v == Py_None)
    return add_json_size(total, 4) ? 1 : -1;
  if (PyBool_Check(v))
    return add_json_size(total, v == Py_True ? 4 : 5) ? 1 : -1;
  if (PyLong_CheckExact(v)) {
    int overflow = 0;
    long long value = PyLong_AsLongLongAndOverflow(v, &overflow);
    if (overflow) {
      PyErr_Clear();
      return 0;
    }
    if (value == -1 && PyErr_Occurred())
      return -1;
    return add_json_size(total, decimal_length(value)) ? 1 : -1;
  }
  /* Floats use msgspec's Ryu spelling; bytes base64; tuples arrays; subclasses
     have conversion hooks. All decline for the caller's existing fallback. */
  if (PyFloat_CheckExact(v) ||
      (!PyList_CheckExact(v) && !PyDict_CheckExact(v)))
    return 0;
  if (depth == LIMIT)
    return 0;
  for (int i = 0; i < depth; i++)
    if (path[i] == v)
      return 0;
  path[depth] = v;
  READ_VIEW(node, v, *budget, 0);
  if (PyList_CheckExact(v)) {
    if (!add_json_size(total, 2))
      return -1;
    Py_ssize_t n = VIEW_SIZE(node);
    for (Py_ssize_t i = 0; i < n; i++) {
      if (i && !add_json_size(total, 1))
        return -1;
      int result = tree_size_walk(VIEW_ITEM(node, i), path, depth + 1,
                                  budget, total);
      if (result != 1)
        return result;
    }
    return 1;
  }
  if (!add_json_size(total, 2))
    return -1;
  PyObject *key, *child;
  Py_ssize_t pos = 0;
  Py_ssize_t first = 1;
  while (VIEW_NEXT(node, &pos, &key, &child)) {
    if (!PyUnicode_CheckExact(key))
      return 0;
    if (!first && !add_json_size(total, 1))
      return -1;
    first = 0;
    Py_ssize_t escaped = escaped_size(key, 0, PyUnicode_GET_LENGTH(key));
    if (escaped < 0 || escaped > PY_SSIZE_T_MAX - 3)
      return 0;
    if (!add_json_size(total, escaped + 3)) /* quoted key plus colon */
      return -1;
    int result = tree_size_walk(child, path, depth + 1, budget, total);
    if (result != 1)
      return result;
  }
  return 1;
}

static PyObject *json_tree_size(PyObject *self, PyObject *value) {
  PyObject *path[LIMIT];
  int budget = SIZE_TREE_BUDGET;
  Py_ssize_t total = 0;
  int result = tree_size_walk(value, path, 0, &budget, &total);
  if (result < 0)
    return NULL;
  if (result == 0)
    Py_RETURN_NONE;
  return PyLong_FromSsize_t(total);
}

static PyObject *json_size_step(PyObject *self, PyObject *const *args,
                                Py_ssize_t argc) {
  SizeCache *cache = NULL;
  if (argc == 5) {
    if (args[4] != Py_None && !Py_IS_TYPE(args[4], &SizeCacheType))
      return PyErr_Format(PyExc_TypeError, "expected a JSON size cache");
    if (args[4] != Py_None)
      cache = (SizeCache *)args[4];
    argc--;
  }
  if (argc != 4 || !PyTuple_CheckExact(args[0]) || !PyLong_CheckExact(args[1]) ||
      !PyLong_CheckExact(args[2]) || !PyLong_CheckExact(args[3])) {
    PyErr_SetString(PyExc_TypeError, "expected parts tuple, index, offset and budget");
    return NULL;
  }
  Py_ssize_t i = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return NULL;
  Py_ssize_t offset = PyLong_AsSsize_t(args[2]);
  if (PyErr_Occurred())
    return NULL;
  Py_ssize_t budget = PyLong_AsSsize_t(args[3]);
  if (PyErr_Occurred())
    return NULL;
  Py_ssize_t count = PyTuple_GET_SIZE(args[0]), size = 0;
  if (budget <= 0 || i < 0 || i > count || offset < 0 || (i == count && offset))
    goto invalid;
  /* Bound work even on runs of empty byte fragments. */
  for (int steps = 0; i < count && size < budget && steps < SIZE_STEPS; steps++) {
    PyObject *part = PyTuple_GET_ITEM(args[0], i);
    Py_ssize_t add;
    if (PyBytes_CheckExact(part)) {
      if (offset)
        goto invalid;
      add = PyBytes_GET_SIZE(part);
      i++;
    } else if (PyUnicode_CheckExact(part)) {
      Py_ssize_t length = PyUnicode_GET_LENGTH(part);
      if (offset && offset >= length)
        goto invalid;
      Py_ssize_t stop = length - offset > SIZE_SLICE ? offset + SIZE_SLICE : length;
      /* Reuse only canonical slices. Arbitrary starting offsets remain
         valid and must neither consume nor populate another cursor's slot. */
      if (cache && offset % SIZE_SLICE == 0) {
        Py_ssize_t slice = offset / SIZE_SLICE;
        Py_BEGIN_CRITICAL_SECTION(cache);
        SizeEntry *slot = size_slot(cache, part, slice);
        if (slot->text != part || slot->slice != slice)
          slot = NULL;
        if (slot && slot->bytes) {
          add = slot->bytes;
        } else {
          add = escaped_size(part, offset, stop);
          if (slot && add >= 0)
            slot->bytes = (uint16_t)add;
        }
        Py_END_CRITICAL_SECTION();
      } else {
        add = escaped_size(part, offset, stop);
      }
      if (add < 0)
        Py_RETURN_NONE;
      if (!offset)
        add += 2;
      offset = stop;
      if (offset == length) {
        offset = 0;
        i++;
      }
    } else {
      PyErr_SetString(PyExc_TypeError, "expected exact bytes or str");
      return NULL;
    }
    if (add > PY_SSIZE_T_MAX - size) {
      PyErr_SetString(PyExc_OverflowError, "JSON size exceeds platform limit");
      return NULL;
    }
    size += add;
  }
  return Py_BuildValue("(nnn)", i, offset, size);
invalid:
  PyErr_SetString(PyExc_ValueError, "invalid JSON cursor or budget");
  return NULL;
}

/* Each step emits at most 15 literals followed by a six-byte escape. */
#define ASCII_STEP_ROOM (15 + 6)
#ifdef HAVE_JSON_AVX2
/* Commit one 32-byte source vector at a time, leaving the bounded tail to
   the existing loop. Each speculative copy can extend one vector ahead. */
__attribute__((target("avx2")))
static Py_ssize_t ascii_run_avx2(const unsigned char *src, Py_ssize_t n,
                                  Py_ssize_t *offset, char *out, Py_ssize_t room) {
  const Py_ssize_t lanes = 32;
  Py_ssize_t i = *offset, used = 0;
  const __m256i control = _mm256_set1_epi8(32);
  const __m256i quote = _mm256_set1_epi8('"');
  const __m256i backslash = _mm256_set1_epi8(92);
  while (n - i >= 2 * lanes && room - used >= 7 * lanes) {
    __m256i v = _mm256_loadu_si256((const __m256i *)(src + i));
    unsigned mask = _mm256_movemask_epi8(_mm256_or_si256(
        _mm256_cmpgt_epi8(control, v),
        _mm256_or_si256(_mm256_cmpeq_epi8(v, quote), _mm256_cmpeq_epi8(v, backslash))));
    _mm256_storeu_si256((__m256i *)(out + used), v);
    Py_ssize_t stop = i + lanes;
    if (mask) {
      Py_ssize_t start = i;
      do {
        Py_ssize_t pos = start + __builtin_ctz(mask);
        used += pos - i;
        i = pos + 1;
        used += write_escape(out + used, src[pos]);
        mask &= mask - 1;
        _mm256_storeu_si256((__m256i *)(out + used),
                            _mm256_loadu_si256((const __m256i *)(src + i)));
      } while (mask);
    }
    used += stop - i;
    i = stop;
  }
  *offset = i;
  return used;
}
#endif

static inline Py_ssize_t ascii_run(const unsigned char *src, Py_ssize_t n,
                                   Py_ssize_t *offset, char *out, Py_ssize_t room) {
  Py_ssize_t i = *offset, used = 0;
#ifdef HAVE_JSON_AVX2
  if (n - i >= JSON_AVX2_MIN_CHARS &&
      room >= JSON_AVX2_MIN_CHARS && __builtin_cpu_supports("avx2"))
    used = ascii_run_avx2(src, n, &i, out, room);
#endif
  while (i < n && room - used >= ASCII_STEP_ROOM) {
#if defined(__SSE2__)
    /* Consume one mask per vector. After each escape a speculative copy
       restores the next literal run. The final copy can read one vector
       ahead and write past 16 six-byte escapes. Only commit this vector. */
    const Py_ssize_t lanes = 16;
    if (n - i >= 2 * lanes && room - used >= 6 * lanes + lanes) {
      __m128i v = _mm_loadu_si128((const __m128i *)(src + i));
      unsigned mask = _mm_movemask_epi8(special_bytes(v));
      _mm_storeu_si128((__m128i *)(out + used), v);
      if (!mask) {
        i += lanes;
        used += lanes;
        continue;
      }
      Py_ssize_t start = i;
      do {
        Py_ssize_t pos = start + __builtin_ctz(mask);
        used += pos - i;
        i = pos + 1;
        used += write_escape(out + used, src[pos]);
        mask &= mask - 1;
        _mm_storeu_si128((__m128i *)(out + used),
                         _mm_loadu_si128((const __m128i *)(src + i)));
      } while (mask);
      used += start + lanes - i;
      i = start + lanes;
      continue;
    }
    if (n - i >= 16) {
      __m128i v = _mm_loadu_si128((const __m128i *)(src + i));
      int skip = copy_literals(v, out + used);
      i += skip;
      used += skip;
      if (skip == 16)
        continue;
    }
#endif
    used += write_ascii(out + used, src[i++]);
  }
  *offset = i;
  return used;
}

/* Escape an exact ASCII range without allocating a substring or quotes. */
static PyObject *escape_ascii(PyObject *self, PyObject *const *args,
                              Py_ssize_t argc) {
  Py_ssize_t start, stop;
  if (!json_range(args, argc, &start, &stop))
    return NULL;
  PyObject *text = args[0];
  if (!PyUnicode_IS_ASCII(text))
    Py_RETURN_NONE;
  const unsigned char *src = PyUnicode_1BYTE_DATA(text) + start;
  Py_ssize_t n = stop - start;
  Py_ssize_t capacity = n + n / 8 + 6;
  PyObject *result = PyBytes_FromStringAndSize(NULL, capacity);
  if (!result)
    return NULL;
  char *out = PyBytes_AS_STRING(result);
  Py_ssize_t i = 0;
  Py_ssize_t used = ascii_run(src, n, &i, out, capacity);
  if (capacity - used < 6 * (n - i)) {
    capacity = used + 6 * (n - i);
    if (_PyBytes_Resize(&result, capacity) < 0)
      return NULL;
    out = PyBytes_AS_STRING(result);
    used += ascii_run(src, n, &i, out + used, capacity - used);
  }
  while (i < n)
    used += write_ascii(out + used, src[i++]);
  if (_PyBytes_Resize(&result, used) < 0)
    return NULL;
  return result;
}

/* Only exact bytes and str are admitted, so the immutable tuple cannot
   reference this iterator. A partial escape needs at most five more bytes. */
typedef struct {
  PyObject_HEAD
  PyObject *parts;
  Py_ssize_t limit, index, offset;
  char pending[6];
  int left;
} JsonBlocks;

static void blocks_dealloc(PyObject *self) {
  Py_DECREF(((JsonBlocks *)self)->parts);
  PyObject_Del(self);
}

/* Encode directly from CPython's canonical representation without creating
   the string's persistent UTF-8 cache. Surrogates are rejected by the caller. */
static inline int write_scalar(char *out, Py_UCS4 c) {
  if (c < 128)
    return write_ascii(out, (unsigned char)c);
  unsigned char *dst = (unsigned char *)out;
  if (c < 0x800) {
    dst[0] = 0xc0 | (c >> 6);
    dst[1] = 0x80 | (c & 63);
    return 2;
  }
  int n = 3;
  if (c < 0x10000) {
    dst[0] = 0xe0 | (c >> 12);
  } else {
    dst[0] = 0xf0 | (c >> 18);
    dst[1] = 0x80 | ((c >> 12) & 63);
    n = 4;
  }
  dst[n - 2] = 0x80 | ((c >> 6) & 63);
  dst[n - 1] = 0x80 | (c & 63);
  return n;
}

#if defined(__SSE2__)
/* Specialize the vector loop once per CPython string width. Leave the
   final characters, partial escapes and any surrogate to blocks_next so
   the scalar path keeps its cursor and lazy Unicode error semantics. */
static inline Py_ssize_t wide_run(const void *data, int kind, Py_ssize_t length,
                                   Py_ssize_t *offset, char *out, Py_ssize_t room) {
  Py_ssize_t i = *offset, used = 0;
  while (length - i >= 16 && room - used >= ASCII_STEP_ROOM) {
    if (kind == PyUnicode_1BYTE_KIND) {
      const Py_UCS1 *src = (const Py_UCS1 *)data + i;
      __m128i v = _mm_loadu_si128((const __m128i *)src);
      unsigned non_ascii = (unsigned)_mm_movemask_epi8(v);
      unsigned ascii_special =
          (unsigned)_mm_movemask_epi8(special_bytes(v)) & ~non_ascii & 0xffff;
      if (!non_ascii && !ascii_special) {
        _mm_storeu_si128((__m128i *)(out + used), v);
        i += 16;
        used += 16;
        continue;
      }
      /* A full Latin-1 lane block maps to two UTF-8 bytes per code point. */
      if (non_ascii == 0xffff && !ascii_special && room - used >= 32) {
        const __m128i zero = _mm_setzero_si128();
        __m128i lo = _mm_unpacklo_epi8(v, zero);
        __m128i hi = _mm_unpackhi_epi8(v, zero);
        const __m128i cont_mask = _mm_set1_epi16(0x003f);
        const __m128i lead_base = _mm_set1_epi16(0x00c0);
        const __m128i cont_base = _mm_set1_epi16(0x0080);
        __m128i lo_lead = _mm_or_si128(_mm_srli_epi16(lo, 6), lead_base);
        __m128i lo_cont =
            _mm_or_si128(_mm_and_si128(lo, cont_mask), cont_base);
        __m128i hi_lead = _mm_or_si128(_mm_srli_epi16(hi, 6), lead_base);
        __m128i hi_cont =
            _mm_or_si128(_mm_and_si128(hi, cont_mask), cont_base);
        _mm_storeu_si128((__m128i *)(out + used),
                         _mm_or_si128(lo_lead, _mm_slli_epi16(lo_cont, 8)));
        _mm_storeu_si128((__m128i *)(out + used + 16),
                         _mm_or_si128(hi_lead, _mm_slli_epi16(hi_cont, 8)));
        i += 16;
        used += 32;
        continue;
      }
      if (room - used >= 16 * 6) {
        for (int k = 0; k < 16; k++) {
          Py_UCS4 c = src[k];
          if (c < 128 && !escape_extra[c])
            out[used++] = (char)c;
          else
            used += write_scalar(out + used, c);
        }
        i += 16;
        continue;
      }
      int skip = copy_literals(narrow16(data, kind, i), out + used);
      if (skip == 16) {
        i += 16;
        used += 16;
        continue;
      }
      i += skip;
      used += skip;
      Py_UCS4 c = PyUnicode_READ(kind, data, i);
      used += c < 128 ? write_escape(out + used, (unsigned char)c)
                      : write_scalar(out + used, c);
      i++;
      continue;
    }
    __m128i v = narrow16(data, kind, i);
    int skip = copy_literals(v, out + used);
    if (skip == 16) {
      i += 16;
      used += 16;
      continue;
    }
    /* Copy a sparse block in spans around the values needing encoding. */
    unsigned specials = (unsigned)_mm_movemask_epi8(special_bytes(v));
    if (!(specials & (specials - 1))) {
      Py_UCS4 c = PyUnicode_READ(kind, data, i + skip);
      if (c >= 0xd800 && c <= 0xdfff)
        break;
      used += skip;
      used += write_scalar(out + used, c);
      char narrowed[16];
      _mm_storeu_si128((__m128i *)narrowed, v);
      memcpy(out + used, narrowed + skip + 1, 15 - skip);
      used += 15 - skip;
      i += 16;
      continue;
    }
    /* Wide strings can saturate during narrowing; encode a bounded block
       scalar-wise while only loading each vector once. */
    if (room - used >= 16 * 6) {
      int processed = 0;
      for (; processed < 16; processed++) {
        Py_UCS4 c = PyUnicode_READ(kind, data, i + processed);
        if (c >= 0xd800 && c <= 0xdfff)
          break;
        used += write_scalar(out + used, c);
      }
      i += processed;
      if (processed < 16) {
        *offset = i;
        return used;
      }
      continue;
    }
    i += skip;
    used += skip;
    Py_UCS4 c = PyUnicode_READ(kind, data, i);
    if (c >= 0xd800 && c <= 0xdfff)
      break;
    used += c < 128 ? write_escape(out + used, (unsigned char)c)
                    : write_scalar(out + used, c);
    i++;
  }
  *offset = i;
  return used;
}
#endif

static PyObject *blocks_next_locked(PyObject *self) {
  JsonBlocks *it = (JsonBlocks *)self;
  Py_ssize_t count = PyTuple_GET_SIZE(it->parts);
  if (it->index == count || !it->limit)
    return NULL;
  PyObject *block = PyBytes_FromStringAndSize(NULL, it->limit);
  if (!block)
    return NULL;
  char *out = PyBytes_AS_STRING(block);
  Py_ssize_t used = 0;
  while (used < it->limit && it->index < count) {
    Py_ssize_t room = it->limit - used;
    if (it->left) {
      int n = Py_MIN(room, it->left);
      memcpy(out + used, it->pending, n);
      used += n;
      it->left -= n;
      memmove(it->pending, it->pending + n, it->left);
      continue;
    }
    PyObject *part = PyTuple_GET_ITEM(it->parts, it->index);
    if (PyBytes_CheckExact(part)) {
      Py_ssize_t length = PyBytes_GET_SIZE(part);
      Py_ssize_t n = Py_MIN(room, length - it->offset);
      memcpy(out + used, PyBytes_AS_STRING(part) + it->offset, n);
      it->offset += n;
      used += n;
      if (it->offset == length) {
        it->index++;
        it->offset = 0;
      }
      continue;
    }
    /* Offset zero denotes the opening quote, then store index + 1. */
    if (it->offset == 0) {
      out[used++] = '"';
      it->offset = 1;
      continue;
    }
    Py_ssize_t i = it->offset - 1, length = PyUnicode_GET_LENGTH(part);
    if (i == length) {
      out[used++] = '"';
      it->index++;
      it->offset = 0;
      continue;
    }
    if (PyUnicode_IS_ASCII(part) && room >= ASCII_STEP_ROOM) {
      used += ascii_run(PyUnicode_1BYTE_DATA(part), length, &i, out + used, room);
    } else {
      int kind = PyUnicode_KIND(part);
      void *data = PyUnicode_DATA(part);
#if defined(__SSE2__)
      if (length - i >= 16 && room >= ASCII_STEP_ROOM) {
        if (kind == PyUnicode_2BYTE_KIND)
          used += wide_run(data, PyUnicode_2BYTE_KIND, length, &i, out + used, room);
        else if (kind == PyUnicode_1BYTE_KIND)
          used += wide_run(data, PyUnicode_1BYTE_KIND, length, &i, out + used, room);
        else
          used += wide_run(data, PyUnicode_4BYTE_KIND, length, &i, out + used, room);
      }
#endif
      while (i < length && used < it->limit) {
        Py_UCS4 c = PyUnicode_READ(kind, data, i);
        if (c >= 0xd800 && c <= 0xdfff) {
          it->index = count;
          Py_DECREF(block);
          PyObject *exc = PyObject_CallFunction(PyExc_UnicodeEncodeError, "sOnns",
              "utf-8", part, i, i + 1, "surrogates not allowed");
          if (exc) {
            PyErr_SetObject(PyExc_UnicodeEncodeError, exc);
            Py_DECREF(exc);
          }
          return NULL;
        }
        i++;
        if (it->limit - used < 6) {
          it->left = write_scalar(it->pending, c);
          break;
        }
        used += write_scalar(out + used, c);
      }
    }
    it->offset = i + 1;
  }
  if (!used) {
    Py_DECREF(block);
    return NULL;
  }
  if (used < it->limit && _PyBytes_Resize(&block, used) < 0)
    return NULL;
  return block;
}

static PyObject *blocks_next(PyObject *self) {
  PyObject *result;
  Py_BEGIN_CRITICAL_SECTION(self);
  result = blocks_next_locked(self);
  Py_END_CRITICAL_SECTION();
  return result;
}

static PyTypeObject JsonBlocksType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "msgspec_ext.json_guard._JsonBlocks",
    .tp_basicsize = sizeof(JsonBlocks),
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_DISALLOW_INSTANTIATION,
    .tp_dealloc = blocks_dealloc,
    .tp_iter = PyObject_SelfIter,
    .tp_iternext = blocks_next,
};

static PyObject *make_json_blocks(PyObject *const *args, Py_ssize_t argc,
                                  int ascii_only) {
  if (argc != 2 || !PyTuple_CheckExact(args[0]) || !PyLong_CheckExact(args[1]))
    return PyErr_Format(PyExc_TypeError, "expected tuple and block size");
  Py_ssize_t limit = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return NULL;
  if (limit <= 0)
    return PyErr_Format(PyExc_ValueError, "expected positive block size");
  /* For small payloads cap the allocation at the maximum possible
     output, saturating before multiplying to avoid integer overflow. */
  Py_ssize_t bound = 0;
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(args[0]); i++) {
    PyObject *part = PyTuple_GET_ITEM(args[0], i);
    if (PyBytes_CheckExact(part)) {
      bound += Py_MIN(limit - bound, PyBytes_GET_SIZE(part));
    } else if (PyUnicode_CheckExact(part) &&
               (!ascii_only || PyUnicode_IS_ASCII(part))) {
      Py_ssize_t n = PyUnicode_GET_LENGTH(part);
      bound += n >= (limit - bound) / 6 ? limit - bound : n * 6 + 2;
    } else {
      return PyErr_Format(PyExc_TypeError, ascii_only ? "expected exact bytes or ASCII str"
                                                      : "expected exact bytes or str");
    }
  }
  JsonBlocks *it = PyObject_New(JsonBlocks, &JsonBlocksType);
  if (!it)
    return NULL;
  it->parts = Py_NewRef(args[0]);
  it->limit = bound;
  it->index = it->offset = it->left = 0;
  return (PyObject *)it;
}

static PyObject *json_ascii_blocks(PyObject *self, PyObject *const *args,
                                   Py_ssize_t argc) {
  return make_json_blocks(args, argc, 1);
}

static PyObject *json_utf8_blocks(PyObject *self, PyObject *const *args,
                                  Py_ssize_t argc) {
  return make_json_blocks(args, argc, 0);
}

/* Every lookup below uses an exact string in a map of exact string keys.
   Do not call arbitrary __eq__ on an unrelated key with the same hash. */
static int plain_keys(PyObject *map) {
  if (!PyDict_CheckExact(map))
    return 0;
  Py_ssize_t pos = 0;
  PyObject *key, *value;
  while (PyDict_Next(map, &pos, &key, &value))
    if (!PyUnicode_CheckExact(key))
      return 0;
  return 1;
}

static int apply_record(PyObject *original, PyObject *const *args,
                        PyObject *rules, PyObject *pending) {
  OWNED PyObject *row = record_view(original);
  if (!row)
    return 0;
  if (!plain_keys(row))
    return 0;
  PyObject *id = PyDict_GetItemWithError(row, args[3]);
  if (!id || id == Py_None ||
      (PyUnicode_CheckExact(id) && !PyUnicode_GET_LENGTH(id)))
    id = PyDict_GetItemWithError(row, args[4]);
  if (!id || id == Py_None)
    return !PyErr_Occurred();
  if (!PyUnicode_CheckExact(id))
    return 0;
  if (!PyUnicode_GET_LENGTH(id))
    return 1;
  PyObject *tag = PyDict_GetItemWithError(row, args[2]);
  if (!tag)
    return !PyErr_Occurred();
  if (!PyUnicode_CheckExact(tag))
    return 0;
  PyObject *action = PyDict_GetItemWithError(rules, tag);
  if (action == Py_True)
    return PyDict_SetItem(pending, id, original) == 0;
  if (action == Py_False && PyDict_GetItemWithError(pending, id))
    return PyDict_DelItem(pending, id) == 0;
  return !PyErr_Occurred();
}

/* Fold a tagged log from a known empty boundary. Validate exact string keys
   before lookups so that even hash collisions cannot run Python callbacks. */
static PyObject *pending_records(PyObject *self, PyObject *const *args,
                                 Py_ssize_t argc) {
  if (argc != 6 || !PyList_CheckExact(args[0]) || !PyLong_CheckExact(args[1]) ||
      !PyUnicode_CheckExact(args[2]) || !PyUnicode_CheckExact(args[3]) ||
      !PyUnicode_CheckExact(args[4]) || !PyDict_CheckExact(args[5]))
    return PyErr_Format(PyExc_TypeError,
                        "expected list, int, three strings and dict");
  Py_ssize_t start = PyLong_AsSsize_t(args[1]);
  if (start == -1 && PyErr_Occurred())
    return NULL;
  PyObject *items = args[0];
  OWNED PyObject *rules = record_view(args[5]);
  if (!rules)
    return NULL;
  if (!PyDict_CheckExact(rules))
    return PyErr_Format(PyExc_TypeError, "expected string tags and boolean actions");
  /* Allocate before borrowing records or checking rules. */
  PyObject *pending = PyDict_New(), *result = NULL;
  if (!pending)
    return NULL;
  Py_ssize_t stop = PyList_GET_SIZE(items), through = start, pos = 0;
  if (start < 0 || start > stop) {
    PyErr_SetString(PyExc_ValueError, "start outside records");
    goto done;
  }
  PyObject *key, *value;
  while (PyDict_Next(rules, &pos, &key, &value)) {
    if (!PyUnicode_CheckExact(key) || !PyBool_Check(value)) {
      PyErr_SetString(PyExc_TypeError, "expected string tags and boolean actions");
      goto done;
    }
  }
  for (Py_ssize_t i = start; i < stop; i++) {
#ifdef Py_GIL_DISABLED
    OWNED PyObject *item = PyList_GetItemRef(items, i);
#else
    PyObject *item = PyList_GET_ITEM(items, i);
#endif
    if (!item || !apply_record(item, args, rules, pending))
      goto decline;
    if (PyDict_GET_SIZE(pending) == 0)
      through = i + 1;
  }
  result = Py_BuildValue("nO", through, pending);
  goto done;
decline:
  if (!PyErr_Occurred())
    result = Py_NewRef(Py_None);
done:
  Py_DECREF(pending);
  return result;
}

static int projection_rules(PyObject *rules) {
  Py_ssize_t pos = 0;
  PyObject *key, *spec;
  while (PyDict_Next(rules, &pos, &key, &spec)) {
    if (!PyUnicode_CheckExact(key) || !PyTuple_CheckExact(spec) ||
        PyTuple_GET_SIZE(spec) != 3)
      return 0;
    for (int i = 0; i < 3; i++) {
      PyObject *names = PyTuple_GET_ITEM(spec, i);
      if (!PyTuple_CheckExact(names))
        return 0;
      for (Py_ssize_t j = 0; j < PyTuple_GET_SIZE(names); j++)
        if (!PyUnicode_CheckExact(PyTuple_GET_ITEM(names, j)))
          return 0;
    }
  }
  return 1;
}

static int project_row(PyObject *item, PyObject *tag, PyObject *rules,
                       PyObject *row) {
  if (!plain_keys(item))
    return 0;
  PyObject *kind = PyDict_GetItemWithError(item, tag);
  if (!kind || !PyUnicode_CheckExact(kind))
    return 0;
  PyObject *spec = PyDict_GetItemWithError(rules, kind);
  if (!spec)
    return 0;
  PyObject *fields = PyTuple_GET_ITEM(spec, 0);
  PyObject *excluded = PyTuple_GET_ITEM(spec, 1);
  PyObject *nonempty = PyTuple_GET_ITEM(spec, 2);
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(excluded); i++)
    if (PyDict_GetItemWithError(item, PyTuple_GET_ITEM(excluded, i)))
      return 0;
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(nonempty); i++) {
    PyObject *v = PyDict_GetItemWithError(item, PyTuple_GET_ITEM(nonempty, i));
    if (!v || !PyUnicode_CheckExact(v) || !PyUnicode_GET_LENGTH(v))
      return 0;
  }
  for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(fields); i++) {
    PyObject *name = PyTuple_GET_ITEM(fields, i);
    PyObject *v = PyDict_GetItemWithError(item, name);
    if (!v || !PyUnicode_CheckExact(v) || PyDict_SetItem(row, name, v) < 0)
      return 0;
  }
  return 1;
}

static PyObject *project_map_prefix(PyObject *self, PyObject *const *args,
                                    Py_ssize_t argc) {
  if (argc != 3 || !PyList_CheckExact(args[0]) ||
      !PyUnicode_CheckExact(args[1]) || !PyDict_CheckExact(args[2]))
    return PyErr_Format(PyExc_TypeError, "expected list, str and dict");
  PyObject *items = args[0];
  Py_ssize_t stop = PyList_GET_SIZE(items), i = 0;
  /* Snapshot the rule table. Tuples and exact strings are immutable. */
#ifdef Py_GIL_DISABLED
  PyObject *rules = record_view(args[2]);
#else
  if (!plain_keys(args[2]))
    return PyErr_Format(PyExc_TypeError, "expected list, str and dict");
  PyObject *rules = PyDict_Copy(args[2]);
#endif
  if (!rules)
    return NULL;
  if (!PyDict_CheckExact(rules) || !projection_rules(rules)) {
    Py_DECREF(rules);
    return PyErr_Format(PyExc_TypeError, "expected string tags and three tuples of strings per rule");
  }
  PyObject *out = PyList_New(0), *row = NULL, *result = NULL;
  if (!out)
    goto done;
  for (; i < stop; i++) {
    /* Allocate before borrowing from the list. GC may run finalizers. */
    if (!row && !(row = PyDict_New()))
      goto done;
    if (i >= PyList_GET_SIZE(items))
      break;
    OWNED PyObject *item = record_at(items, i);
    if (!item || !project_row(item, args[1], rules, row))
      break;
    if (PyDict_GET_SIZE(row)) {
      if (PyList_Append(out, row) < 0)
        goto done;
      Py_CLEAR(row);
    }
  }
  if (!PyErr_Occurred())
    result = Py_BuildValue("nO", i, out);
done:
  Py_XDECREF(row);
  Py_XDECREF(out);
  Py_DECREF(rules);
  return result;
}

/* The walk creates only bytes and appends to a private list. No Python
   conversions or callbacks while references into mutable inputs are borrowed. */
typedef struct {
  PyObject *parts, *block;
  char *buf;
  Py_ssize_t used, capacity, minimum;
  int budget;
} TextParts;

static int text_flush(TextParts *s) {
  if (!s->used)
    return 1;
  if (_PyBytes_Resize(&s->block, s->used) < 0)
    return 0;
  int rc = PyList_Append(s->parts, s->block);
  Py_CLEAR(s->block);
  s->capacity = s->used = 0;
  return rc == 0;
}

/* Grow a private bytes object and publish it only after trimming the tail. */
static int text_room(TextParts *s, Py_ssize_t n) {
  if (s->used + n <= s->capacity)
    return 1;
  if (s->used + n > TEXT_BUFFER && !text_flush(s))
    return 0;
  Py_ssize_t want = Py_MAX(256, Py_MAX(s->capacity * 2, s->used + n));
  s->capacity = Py_MIN(want, TEXT_BUFFER);
  if (s->block) {
    if (_PyBytes_Resize(&s->block, s->capacity) < 0)
      return 0;
  } else {
    s->block = PyBytes_FromStringAndSize(NULL, s->capacity);
    if (!s->block)
      return 0;
  }
  s->buf = PyBytes_AS_STRING(s->block);
  return 1;
}

static int text_string(TextParts *s, PyObject *str) {
  Py_ssize_t n = PyUnicode_GET_LENGTH(str);
  if (n >= s->minimum)
    return text_flush(s) && PyList_Append(s->parts, str) == 0;
  /* minimum is bounded at entry so a complete escaped string fits. */
  if (!text_room(s, n * 6 + 2))
    return 0;
  s->buf[s->used++] = '"';
  int kind = PyUnicode_KIND(str);
  void *data = PyUnicode_DATA(str);
  Py_ssize_t i = 0;
  while (i < n) {
#if defined(__SSE2__)
    /* text_room reserved six bytes per remaining code point. */
    if (n - i >= 16) {
      int skip = copy_literals(narrow16(data, kind, i), s->buf + s->used);
      i += skip;
      s->used += skip;
      if (skip == 16)
        continue;
    }
#endif
    Py_UCS4 c = PyUnicode_READ(kind, data, i);
    i++;
    if (c >= 0xd800 && c <= 0xdfff)
      return 0;
    s->used += write_scalar(s->buf + s->used, c);
  }
  s->buf[s->used++] = '"';
  return 1;
}

static int text_walk(TextParts *s, PyObject *v, int depth) {
  if (depth < 0 || --s->budget < 0)
    return 0;
  if (PyUnicode_CheckExact(v))
    return text_string(s, v);
  if (!text_room(s, 5))
    return 0;
  if (v == Py_None || PyBool_Check(v)) {
    const char *lit = v == Py_None ? "null" : v == Py_True ? "true" : "false";
    int n = v == Py_False ? 5 : 4;
    memcpy(s->buf + s->used, lit, n);
    s->used += n;
    return 1;
  }
  int map = PyDict_CheckExact(v);
  if (!map && !PyList_CheckExact(v))
    return 0;
  READ_VIEW(node, v, s->budget, 0);
  s->buf[s->used++] = map ? '{' : '[';
  Py_ssize_t pos = 0, n = VIEW_SIZE(node);
  for (Py_ssize_t i = 0; i < n; i++) {
    if (!text_room(s, 1))
      return 0;
    if (i)
      s->buf[s->used++] = ',';
    PyObject *key, *child;
    if (map) {
      if (!VIEW_NEXT(node, &pos, &key, &child) || !PyUnicode_CheckExact(key) ||
          !text_string(s, key) || !text_room(s, 1))
        return 0;
      s->buf[s->used++] = ':';
    } else {
      child = VIEW_ITEM(node, i);
    }
    if (!text_walk(s, child, depth - 1))
      return 0;
  }
  if (!text_room(s, 1))
    return 0;
  s->buf[s->used++] = map ? '}' : ']';
  return 1;
}

static PyObject *json_text_parts(PyObject *self, PyObject *const *args,
                                 Py_ssize_t argc) {
  if (argc != 3 || !PyLong_CheckExact(args[1]) || !PyLong_CheckExact(args[2]))
    return PyErr_Format(PyExc_TypeError, "expected value, minimum and depth");
  Py_ssize_t minimum = PyLong_AsSsize_t(args[1]);
  Py_ssize_t depth = PyLong_AsSsize_t(args[2]);
  if (PyErr_Occurred())
    return NULL;
  if (minimum < 1 || minimum > (TEXT_BUFFER - 2) / 6 || depth < 0 || depth > LIMIT)
    return PyErr_Format(PyExc_ValueError, "invalid string threshold or depth");
  PyObject *parts = PyList_New(0);
  if (!parts)
    return NULL;
  TextParts s = {.parts = parts, .minimum = minimum, .budget = WALK_BUDGET};
  int ok = text_walk(&s, args[0], (int)depth) && text_flush(&s);
  Py_XDECREF(s.block);
  PyObject *result = ok ? PyList_AsTuple(parts) : NULL;
  Py_DECREF(parts);
  if (!ok && !PyErr_Occurred())
    Py_RETURN_NONE;
  return result;
}

#include "chatml.h"

static PyMethodDef methods[] = {
    {"chatml_json_parts", (PyCFunction)chatml_json_parts, METH_FASTCALL,
     "chatml_json_parts(records, minimum, cache=None, include_commentary=False, include_message_ids=False, /)\n--\n\nProject plain ChatML directly into JSON bytes and shared strings."},
    {"json_size_cache", json_size_cache, METH_NOARGS,
     "json_size_cache()\n--\n\nCreate an empty bounded JSON size cache."},
    {"project_chatml", (PyCFunction)project_chatml, METH_FASTCALL,
     "project_chatml(records, cache=None, include_commentary=False, include_message_ids=False, /)\n--\n\nProject plain ChatML without reasoning, or return None."},
    {"project_map_prefix", (PyCFunction)project_map_prefix, METH_FASTCALL,
     "project_map_prefix(records, tag, rules, /)\n--\n\nProject a prefix of tagged string maps and return (consumed, rows)."},
    {"json_text_parts", (PyCFunction)json_text_parts, METH_FASTCALL,
     "json_text_parts(value, minimum, depth, /)\n--\n\nSnapshot a text tree into bytes and shared strings, or return None."},
    {"json_utf8_blocks", (PyCFunction)json_utf8_blocks, METH_FASTCALL,
     "json_utf8_blocks(parts, block_size, /)\n--\n\nStream bytes and JSON-quoted Unicode strings as UTF-8 blocks."},
    {"json_ascii_blocks", (PyCFunction)json_ascii_blocks, METH_FASTCALL,
     "json_ascii_blocks(parts, block_size, /)\n--\n\nStream raw bytes and quoted "
     "ASCII strings into fixed-size bytes blocks."},
    {"escape_ascii", (PyCFunction)escape_ascii, METH_FASTCALL,
     "escape_ascii(text, start, stop, /)\n--\n\nEscape an ASCII range as "
     "JSON bytes without quotes, or return None for non-ASCII."},
    {"json_tree_size", json_tree_size, METH_O,
     "json_tree_size(value, /)\n--\n\nReturn the compact JSON byte length of "
     "a plain tree, or None when unsupported."},
    {"json_size_step", (PyCFunction)json_size_step, METH_FASTCALL,
     "json_size_step(parts, index, offset, budget, cache=None, /)\n--\n\nReturn the next cursor "
     "and byte count, or None for invalid Unicode."},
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
    {"string_identity_mask", (PyCFunction)string_identity_mask, METH_FASTCALL,
     "string_identity_mask(value, targets, /)\n--\n\nMatch exact strings by identity in plain lists and dict values."},
    {"distinct_strings", (PyCFunction)distinct_strings, METH_FASTCALL,
     "distinct_strings(records, field, /)\n--\n\nCollect distinct nonempty "
     "strings in first occurrence order, or return None."},
    {"pending_records", (PyCFunction)pending_records, METH_FASTCALL,
     "pending_records(records, start, tag, key, fallback, actions, /)\n--\n\n"
     "Return the latest empty boundary and open records, or None."},
    {"unique_strings", (PyCFunction)unique_strings, METH_FASTCALL,
     "unique_strings(records, field, /)\n--\n\nCheck for distinct nonempty "
     "strings in one field of a list of dictionaries."},
    {"msgpack_map", (PyCFunction)msgpack_map, METH_FASTCALL,
     "msgpack_map(data, tag, /)\n--\n\nCheck a compact tagged MessagePack map "
     "of JSON values."},
    {"is_plain_tree", is_plain_tree, METH_O,
     "is_plain_tree(value, /)\n--\n\nCheck for an alias-free builtin tree, or return None when inconclusive."},
    {"copy_plain_tree", copy_plain_tree, METH_O,
     "copy_plain_tree(value, /)\n--\n\nCopy an alias-free exact builtin tree, or return None."},
    {"same_plain_tree", (PyCFunction)same_plain_tree, METH_FASTCALL,
     "same_plain_tree(source, copied, /)\n--\n\nCompare exact history trees by "
     "structure, insertion order and leaf identity."},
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
  if (PyType_Ready(&SizeCacheType) < 0)
    return NULL;
  if (PyType_Ready(&AsciiBufferType) < 0 || PyType_Ready(&JsonBlocksType) < 0)
    return NULL;
  PyObject *m = PyModule_Create(&module);
#ifdef Py_GIL_DISABLED
  if (m && PyUnstable_Module_SetGIL(m, Py_MOD_GIL_NOT_USED) < 0)
    Py_CLEAR(m);
#endif
  return m;
}
