#include "lyrics.h"
#include <libxml/parser.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
static int64_t clock_value(xmlNode *node, const char *key) {
  xmlChar *raw = xmlGetProp(node, BAD_CAST key);
  if (!raw)
    return -1;
  const char *p = (const char *)raw;
  double seconds = 0;
  bool valid = true;
  for (int i = 0; i < 3; i++) {
    char *end;
    double part = strtod(p, &end);
    if (end == p || !isfinite(part) || part < 0 || part > 864000 ||
        (i && part >= 60)) {
      valid = false;
      break;
    }
    seconds = seconds * 60 + part;
    if (!strcmp(end, "ms") && !i) {
      seconds /= 1000;
      break;
    }
    if (!*end || !strcmp(end, "s"))
      break;
    if (*end != ':' || i == 2 || floor(part) != part) {
      valid = false;
      break;
    }
    p = end + 1;
  }
  xmlFree(raw);
  return valid && seconds <= 864000 ? llround(seconds * 1000000) : -1;
}
static bool segments(xmlNode *nodes, Line *l, size_t *length) {
  for (xmlNode *n = nodes; n; n = n->next) {
    if (n->type == XML_TEXT_NODE || n->type == XML_CDATA_SECTION_NODE) {
      size_t bytes = xmlStrlen(n->content);
      if (bytes > 16384 - *length)
        return false;
      char *next = realloc(l->text, *length + bytes + 1);
      if (!next)
        return false;
      l->text = next;
      memcpy(next + *length, n->content, bytes + 1);
      *length += bytes;
    } else if (n->type == XML_ELEMENT_NODE) {
      int64_t start = clock_value(n, "begin");
      size_t index = l->count;
      if (start >= 0 && (!l->count || start >= l->words[l->count - 1].time)) {
        if (l->count >= 2048)
          return false;
        Cue *c = realloc(l->words, (l->count + 1) * sizeof(*c));
        if (!c)
          return false;
        l->words = c;
        c[l->count++] =
            (Cue){.time = start, .byte = *length, .end = clock_value(n, "end")};
      }
      if (!segments(n->children, l, length))
        return false;
      if (index < l->count && l->words[index].time == start)
        l->words[index].end_byte = *length;
    }
  }
  return true;
}
static bool paragraphs(xmlNode *node, Lyrics *d) {
  for (; node; node = node->next) {
    if (node->type != XML_ELEMENT_NODE)
      continue;
    if (xmlStrEqual(node->name, BAD_CAST "p")) {
      int64_t start = clock_value(node, "begin");
      if (start < 0)
        continue;
      if (d->count >= 8192)
        return false;
      Line *lines = realloc(d->lines, (d->count + 1) * sizeof(*lines));
      if (!lines)
        return false;
      d->lines = lines;
      Line *l = &lines[d->count++];
      *l = (Line){
          .time = start, .end = clock_value(node, "end"), .text = strdup("")};
      size_t len = 0;
      if (!l->text || !segments(node->children, l, &len))
        return false;
    } else if (!paragraphs(node->children, d))
      return false;
  }
  return true;
}
static int order(const void *a, const void *b) {
  const Line *x = a, *y = b;
  return (x->time > y->time) - (x->time < y->time);
}
Lyrics *ttml_parse(const char *src) {
  if (!src || strlen(src) > 1024 * 1024 || strstr(src, "<!DOCTYPE"))
    return NULL;
  xmlDoc *xml =
      xmlReadMemory(src, (int)strlen(src), NULL, "UTF-8",
                    XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
  if (!xml)
    return NULL;
  Lyrics *d = calloc(1, sizeof(*d));
  xmlNode *root = xmlDocGetRootElement(xml);
  if (!d || !root || !xmlStrEqual(root->name, BAD_CAST "tt") ||
      xml->intSubset || xml->extSubset || !paragraphs(root->children, d) ||
      !d->count) {
    lyrics_free(d);
    d = NULL;
  } else {
    d->synced = true;
    qsort(d->lines, d->count, sizeof(*d->lines), order);
  }
  xmlFreeDoc(xml);
  return d;
}
