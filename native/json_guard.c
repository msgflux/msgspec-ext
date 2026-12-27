#include <Python.h>
#include <math.h>
#define LIMIT 64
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
  int budget = 65536;
  return PyBool_FromLong(walk(args[0], path, &budget, 0, low, high));
}
static PyMethodDef methods[] = {
    {"eligible", (PyCFunction)eligible, METH_FASTCALL,
     "eligible(value, low, high, /)\n--\n\nCheck native JSON types and exclude "
     "non-ASCII values in the given length range."},
    {NULL}};
static struct PyModuleDef module = {PyModuleDef_HEAD_INIT, "json_guard", NULL,
                                    -1, methods};
PyMODINIT_FUNC PyInit_json_guard(void) { return PyModule_Create(&module); }
