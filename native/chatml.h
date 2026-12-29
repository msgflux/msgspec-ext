/* Project plain response records for ChatML consumers that omit reasoning,
   item IDs and phase labels. Unsupported records require a full replay. */

typedef struct {
  TextParts text;
  /* Borrowed only during the callback-free bytes walk. */
  PyObject *pending;
  int emitted, group, after_group;
} ChatWriter;

static int chat_bytes(TextParts *s, const char *data, Py_ssize_t n) {
  if (!text_room(s, n))
    return 0;
  memcpy(s->buf + s->used, data, n);
  s->used += n;
  return 1;
}

#define PUT(literal) chat_bytes(s, literal, sizeof(literal) - 1)

/* Delay assistant commentary until the next visible row determines whether
   content belongs after tool_calls or in its own assistant message. */
static int chat_finish(ChatWriter *w) {
  TextParts *s = &w->text;
  w->after_group = w->group;
  if (w->group) {
    if (!PUT("]") || (w->pending &&
        (!PUT(",\"content\":") || !text_string(s, w->pending))) || !PUT("}"))
      return 0;
    w->group = 0;
  } else if (w->pending) {
    if ((w->emitted && !PUT(",")) || !PUT("{\"role\":\"assistant\",\"content\":") ||
        !text_string(s, w->pending) || !PUT("}"))
      return 0;
    w->emitted = 1;
  }
  w->pending = NULL;
  return 1;
}

static int chat_call(ChatWriter *w, PyObject *id, PyObject *name, PyObject *args) {
  TextParts *s = &w->text;
  if (w->group) {
    if (!PUT(","))
      return 0;
  } else {
    if ((w->pending && w->after_group) || (w->emitted && !PUT(",")) ||
        !PUT("{\"role\":\"assistant\",\"tool_calls\":["))
      return 0;
    w->group = w->emitted = 1;
  }
  return PUT("{\"id\":") && text_string(s, id) &&
         PUT(",\"type\":\"function\",\"function\":{\"name\":") &&
         text_string(s, name) && PUT(",\"arguments\":") &&
         text_string(s, args) && PUT("}}");
}

static int chat_message(ChatWriter *w, PyObject *role, PyObject *id,
                        PyObject *content, int commentary) {
  TextParts *s = &w->text;
  if (!chat_finish(w))
    return 0;
  if (commentary) {
    w->pending = content;
    return 1;
  }
  if (w->emitted && !PUT(","))
    return 0;
  w->emitted = 1;
  return PUT("{\"role\":") && text_string(s, role) &&
         (!id || (PUT(",\"tool_call_id\":") && text_string(s, id))) &&
         PUT(",\"content\":") && text_string(s, content) && PUT("}");
}
#undef PUT

static inline PyObject *chat_project(PyObject *items, SizeCache *cache,
                                     ChatWriter *writer) {
  if (!PyList_CheckExact(items))
    return PyErr_Format(PyExc_TypeError, "expected a list of records");

  /* Local keys avoid shared Python objects across interpreters. */
  enum {
    TAG, ROLE, CONTENT, VISIBILITY, CALL_ID, NAME, ARGUMENTS, ID, FUNCTION,
    TOOL_CALLS, OUTPUT, TOOL_CALL_ID, ASSISTANT, TOOL, PROVIDER_STATE, PHASE, NKEYS
  };
  static const char *const names[NKEYS] = {
    "type", "role", "content", "visibility", "call_id", "name", "arguments",
    "id", "function", "tool_calls", "output", "tool_call_id", "assistant",
    "tool", "provider_state", "phase"
  };
  PyObject *keys[NKEYS] = {NULL};
  PyObject *out = NULL, *msg = NULL, *call = NULL, *fn = NULL, *calls = NULL;
  Py_ssize_t stop = PyList_GET_SIZE(items);
  int commentary = 0;
  for (int k = 0; k < NKEYS; k++) {
    keys[k] = PyUnicode_FromString(names[k]);
    if (!keys[k])
      goto decline;
  }
  out = PyList_New(0);
  if (!out || (writer && !chat_bytes(&writer->text, "[", 1)))
    goto decline;

#define FIELD(k) PyDict_GetItemWithError(row, keys[k])
#define IS_TEXT(v) ((v) && PyUnicode_CheckExact(v))
#define MATCH(v, literal) (PyUnicode_CompareWithASCIIString(v, literal) == 0)
#define SET(d, k, v) do { \
    if (PyDict_SetItem(d, keys[k], v) < 0) goto decline; \
  } while (0)

  if (writer) {
    if (stop > WALK_BUDGET)
      goto decline;
    writer->text.parts = out;
  }
  for (Py_ssize_t i = 0; i < stop; i++) {
    /* Allocate before borrowing from the input. A GC finalizer could
       otherwise invalidate the row or one of its fields. */
    if (!writer && ((!msg && !(msg = PyDict_New())) ||
                    (!call && !(call = PyDict_New())) ||
                    (!fn && !(fn = PyDict_New()))))
      goto decline;
    if (i >= PyList_GET_SIZE(items))
      goto decline;
    PyObject *row = PyList_GET_ITEM(items, i);
    if (!plain_keys(row))
      goto decline;
    PyObject *tag = FIELD(TAG);
    if (!IS_TEXT(tag))
      goto decline;
    if (MATCH(tag, "turn") || MATCH(tag, "reasoning") ||
        MATCH(tag, "model_configuration"))
      continue;
    if (FIELD(PROVIDER_STATE))
      goto decline;
    if (MATCH(tag, "message")) {
      PyObject *role = FIELD(ROLE), *content = FIELD(CONTENT);
      PyObject *visibility = FIELD(VISIBILITY);
      if (!IS_TEXT(role) || !IS_TEXT(content) || FIELD(PHASE) ||
          (visibility && (!IS_TEXT(visibility) || !MATCH(visibility, "commentary"))))
        goto decline;
      remember_text(cache, content);
      if (writer) {
        if (!chat_message(writer, role, NULL, content,
                          visibility && MATCH(role, "assistant")))
          goto decline;
        continue;
      }
      SET(msg, ROLE, role);
      SET(msg, CONTENT, content);
      commentary = visibility && MATCH(role, "assistant");
    } else if (MATCH(tag, "function_call")) {
      PyObject *id = FIELD(CALL_ID), *name = FIELD(NAME), *args = FIELD(ARGUMENTS);
      if (!IS_TEXT(id) || !PyUnicode_GET_LENGTH(id) || !IS_TEXT(name) ||
          !IS_TEXT(args) || !PyUnicode_GET_LENGTH(args))
        goto decline;
      remember_text(cache, args);
      if (writer) {
        if (!chat_call(writer, id, name, args))
          goto decline;
        continue;
      }
      SET(fn, NAME, name);
      SET(fn, ARGUMENTS, args);
      SET(call, ID, id);
      SET(call, TAG, keys[FUNCTION]);
      SET(call, FUNCTION, fn);
      Py_CLEAR(fn);
      Py_ssize_t n = PyList_GET_SIZE(out);
      PyObject *prev = n ? PyList_GET_ITEM(out, n - 1) : NULL;
      PyObject *group = prev ? PyDict_GetItemWithError(prev, keys[TOOL_CALLS]) : NULL;
      if (group) {
        if (PyList_Append(group, call) < 0)
          goto decline;
        Py_CLEAR(call);
        continue;
      }
      /* Size singleton groups exactly, as Python does for [call]. No
         input fields are borrowed across the list allocation. */
      calls = PyList_New(1);
      if (!calls)
        goto decline;
      PyList_SET_ITEM(calls, 0, call);
      call = NULL;
      SET(msg, ROLE, keys[ASSISTANT]);
      SET(msg, TOOL_CALLS, calls);
      Py_CLEAR(calls);
      if (commentary) {
        /* A second commentary within a call group needs the general merger. */
        if (!prev || (n > 1 && PyDict_GetItemWithError(
                PyList_GET_ITEM(out, n - 2), keys[TOOL_CALLS])))
          goto decline;
        PyObject *content = PyDict_GetItemWithError(prev, keys[CONTENT]);
        if (!content)
          goto decline;
        SET(msg, CONTENT, content);
        PyList_SET_ITEM(out, n - 1, msg);
        Py_DECREF(prev);
        msg = NULL;
        commentary = 0;
        continue;
      }
    } else if (MATCH(tag, "function_call_output")) {
      PyObject *id = FIELD(CALL_ID), *output = FIELD(OUTPUT);
      if (!IS_TEXT(id) || !IS_TEXT(output))
        goto decline;
      remember_text(cache, output);
      if (writer) {
        if (!chat_message(writer, keys[TOOL], id, output, 0))
          goto decline;
        continue;
      }
      SET(msg, ROLE, keys[TOOL]);
      SET(msg, TOOL_CALL_ID, id);
      SET(msg, CONTENT, output);
      commentary = 0;
    } else {
      goto decline;
    }
    if (PyList_Append(out, msg) < 0)
      goto decline;
    Py_CLEAR(msg);
  }
#undef FIELD
#undef IS_TEXT
#undef MATCH
#undef SET
  if (writer) {
    if (!chat_finish(writer) || !chat_bytes(&writer->text, "]", 1) ||
        !text_flush(&writer->text))
      goto decline;
    Py_SETREF(out, PyList_AsTuple(out));
  }
  goto done;
decline:
  Py_CLEAR(out);
  if (!PyErr_Occurred())
    out = Py_NewRef(Py_None);
done:
  Py_XDECREF(msg);
  Py_XDECREF(call);
  Py_XDECREF(fn);
  Py_XDECREF(calls);
  for (int k = 0; k < NKEYS; k++)
    Py_XDECREF(keys[k]);
  return out;
}

static PyObject *project_chatml(PyObject *self, PyObject *const *args,
                                Py_ssize_t argc) {
  if (argc != 1 && argc != 2)
    return PyErr_Format(PyExc_TypeError, "expected records and optional cache");
  PyObject *cache = argc == 2 ? args[1] : Py_None;
  if (cache != Py_None && !Py_IS_TYPE(cache, &SizeCacheType))
    return PyErr_Format(PyExc_TypeError, "expected a JSON size cache");
  return chat_project(args[0], cache == Py_None ? NULL : (SizeCache *)cache, NULL);
}

static PyObject *chatml_json_parts(PyObject *self, PyObject *const *args,
                                   Py_ssize_t argc) {
  if ((argc != 2 && argc != 3) || !PyLong_CheckExact(args[1]))
    return PyErr_Format(PyExc_TypeError, "expected records, minimum and optional cache");
  Py_ssize_t minimum = PyLong_AsSsize_t(args[1]);
  if (PyErr_Occurred())
    return NULL;
  /* All fixed JSON keys and values must remain inline. */
  if (minimum <= 12 || minimum > (TEXT_BUFFER - 2) / 6)
    return PyErr_Format(PyExc_ValueError, "invalid string threshold");
  PyObject *cache = argc == 3 ? args[2] : Py_None;
  if (cache != Py_None && !Py_IS_TYPE(cache, &SizeCacheType))
    return PyErr_Format(PyExc_TypeError, "expected a JSON size cache");
  ChatWriter writer = {.text = {.minimum = minimum}};
  PyObject *out = chat_project(args[0], cache == Py_None ? NULL : (SizeCache *)cache,
                               &writer);
  Py_XDECREF(writer.text.block);
  return out;
}
