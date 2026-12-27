#include <Python.h>
#include <stdint.h>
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
// False always delegates to the application's normal decoder.
static PyObject *msgpack_map(PyObject *self, PyObject *const *args,
                             Py_ssize_t argc) {
  if (argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected data and tag");
  PyObject *b = args[0];
  if (!PyLong_CheckExact(args[1]))
    Py_RETURN_FALSE;
  int overflow = 0;
  long tag = PyLong_AsLongAndOverflow(args[1], &overflow);
  if (overflow || tag < 0 || tag > 127)
    Py_RETURN_FALSE;
  if (!PyBytes_CheckExact(b))
    Py_RETURN_FALSE;
  FrameReader r = {(const unsigned char *)PyBytes_AS_STRING(b),
                   (size_t)PyBytes_GET_SIZE(b)};
  if (r.left < 3 || r.p[0] != 0x92 || r.p[1] != tag)
    Py_RETURN_FALSE;
  unsigned m = r.p[2];
  if ((m & 0xf0) != 0x80 && m != 0xde && m != 0xdf)
    Py_RETURN_FALSE;
  frame_take(&r, 2);
  return PyBool_FromLong(frame_value(&r, 0, 0) && r.left == 0);
}
