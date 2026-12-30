/* Bounded identity cache owned by one caller. Only exact, immutable strings
   admitted during projection can be retained. HTTP sizing never adds keys. */
#define SIZE_CACHE_BITS 10
#define SIZE_CACHE_SLOTS (1u << SIZE_CACHE_BITS)
#define SIZE_CACHE_MIN_CHARS 512
#if SIZE_SLICE * 6 > UINT16_MAX || SIZE_CACHE_SLOTS > UINT16_MAX
#error "JSON size cache entries require 16-bit slice indices and sizes"
#endif

typedef struct {
  PyObject *text;
  uint16_t slice, bytes;
} SizeEntry;

typedef struct {
  PyObject_HEAD
  SizeEntry slots[SIZE_CACHE_SLOTS];
} SizeCache;

static void size_cache_free(PyObject *self) {
  SizeCache *cache = (SizeCache *)self;
  for (size_t i = 0; i < SIZE_CACHE_SLOTS; i++)
    Py_XDECREF(cache->slots[i].text);
  Py_TYPE(self)->tp_free(self);
}

static PyTypeObject SizeCacheType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "msgspec_ext.json_guard._SizeCache",
    .tp_basicsize = sizeof(SizeCache),
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_dealloc = size_cache_free,
};

static PyObject *json_size_cache(PyObject *self, PyObject *unused) {
  return PyType_GenericAlloc(&SizeCacheType, 0);
}

static inline SizeEntry *size_slot(SizeCache *cache, PyObject *text, size_t slice) {
  /* Mix aligned addresses. A collision is a miss, never proof of identity. */
  uint64_t mixed = ((uintptr_t)text >> 4) * UINT64_C(11400714819323198485);
  size_t start = mixed >> (64 - SIZE_CACHE_BITS);
  return &cache->slots[(start + slice) & (SIZE_CACHE_SLOTS - 1)];
}

static inline void remember_text(SizeCache *cache, PyObject *text) {
  if (!cache || PyUnicode_GET_LENGTH(text) < SIZE_CACHE_MIN_CHARS)
    return;
  /* Each full slice expands to at most SIZE_SLICE * 6 bytes, fitting
     uint16_t. Larger texts beyond the table use ordinary sizing. */
  Py_ssize_t length = PyUnicode_GET_LENGTH(text);
  Py_ssize_t last = Py_MIN((length - 1) / SIZE_SLICE, SIZE_CACHE_SLOTS - 1);
  Py_BEGIN_CRITICAL_SECTION(cache);
  for (Py_ssize_t i = 0; i <= last; i++) {
    SizeEntry *slot = size_slot(cache, text, i);
    if (!slot->text || PyUnicode_GET_LENGTH(slot->text) < length) {
      Py_XSETREF(slot->text, Py_NewRef(text));
      slot->slice = (uint16_t)i;
      slot->bytes = 0;
    }
  }
  Py_END_CRITICAL_SECTION();
}
