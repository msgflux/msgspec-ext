/* Recursive readers only hold a container lock while pinning its immediate
   children. Recursion, allocations of Python objects and decrefs all happen
   outside that lock. The caller still owns synchronization of a whole tree. */
#ifdef Py_GIL_DISABLED
#if PY_VERSION_HEX < 0x030e0000
#error "Native free-threaded wheels require CPython 3.14+"
#endif

/* Native wheels use GCC. Scope cleanup covers early returns and loop exits. */
static void drop_ref(PyObject **p) { Py_XDECREF(*p); }
#define OWNED __attribute__((cleanup(drop_ref)))

typedef struct {
  PyObject **refs;
  PyObject *local[12];
  Py_ssize_t size, used;
} ReadView;

static void release_view(ReadView *view) {
  for (Py_ssize_t i = 0; i < view->used; i++)
    Py_DECREF(view->refs[i]);
  if (view->refs != view->local)
    PyMem_Free(view->refs);
}

static int pin_view(ReadView *view, PyObject *source, Py_ssize_t limit) {
  int map = PyDict_CheckExact(source);
  Py_BEGIN_CRITICAL_SECTION(source);
  Py_ssize_t n = map ? PyDict_GET_SIZE(source) : PyList_GET_SIZE(source);
  if (n <= limit && n <= PY_SSIZE_T_MAX / 2) {
    Py_ssize_t slots = map ? 2 * n : n;
    view->refs = slots <= 12 ? view->local : PyMem_Calloc(slots, sizeof(PyObject *));
    if (view->refs) {
      view->size = n;
      if (map) {
        Py_ssize_t pos = 0;
        PyObject *k, *v;
        while (PyDict_Next(source, &pos, &k, &v)) {
          view->refs[view->used++] = Py_NewRef(k);
          view->refs[view->used++] = Py_NewRef(v);
        }
      } else {
        for (Py_ssize_t i = 0; i < n; i++)
          view->refs[view->used++] = Py_NewRef(PyList_GET_ITEM(source, i));
      }
    }
  }
  Py_END_CRITICAL_SECTION();
  return view->refs != NULL;
}

#define READ_VIEW(name, source, limit, fail) \
  ReadView name __attribute__((cleanup(release_view))) = {0}; \
  if (!pin_view(&name, source, limit)) return fail
#define VIEW_SIZE(name) ((name).size)
#define VIEW_ITEM(name, i) ((name).refs[i])
static inline int view_next(const ReadView *view, Py_ssize_t *pos,
                            PyObject **key, PyObject **value) {
  if (*pos >= view->used)
    return 0;
  *key = view->refs[(*pos)++];
  *value = view->refs[(*pos)++];
  return 1;
}
#define VIEW_NEXT(name, pos, key, value) view_next(&(name), pos, key, value)

/* A private exact-string-key dictionary permits multiple borrowed field
   lookups. Never hash or compare an untrusted custom key. */
static PyObject *record_view(PyObject *source) {
  if (!PyDict_CheckExact(source))
    return Py_NewRef(Py_None);
  READ_VIEW(view, source, PY_SSIZE_T_MAX, PyErr_NoMemory());
  PyObject *copy = PyDict_New();
  if (!copy)
    return NULL;
  for (Py_ssize_t i = 0; i < view.used; i += 2) {
    PyObject *key = view.refs[i];
    if (!PyUnicode_CheckExact(key) ||
        PyDict_SetItem(copy, key, view.refs[i + 1]) < 0) {
      Py_DECREF(copy);
      return PyErr_Occurred() ? NULL : Py_NewRef(Py_None);
    }
  }
  return copy;
}

static inline PyObject *record_at(PyObject *items, Py_ssize_t i) {
  OWNED PyObject *item = PyList_GetItemRef(items, i);
  if (!item) {
    if (!PyErr_ExceptionMatches(PyExc_IndexError))
      return NULL;
    PyErr_Clear();
    return Py_NewRef(Py_None);
  }
  return record_view(item);
}
#else
#define OWNED
#define READ_VIEW(name, source, limit, fail) PyObject *name = (source)
#define VIEW_SIZE(name) (PyList_CheckExact(name) ? PyList_GET_SIZE(name) : PyDict_GET_SIZE(name))
#define VIEW_ITEM(name, i) PyList_GET_ITEM(name, i)
#define VIEW_NEXT(name, pos, key, value) PyDict_Next(name, pos, key, value)
#define record_view(source) (source)
#define record_at(items, i) PyList_GET_ITEM(items, i)
#endif
