#ifndef JDEDIT_JSONFMT_H
#define JDEDIT_JSONFMT_H

/* Format and validate a UTF-8 JSON document.
   Returns a newly malloc'd formatted UTF-8 string (CRLF newlines, 2-space
   indentation, trailing newline) or NULL on error. On error *errLine and
   *errCol receive 1-based source coordinates and *errMsg a static message. */
char *JsonFormatString(const char *input, int *errLine, int *errCol,
                       const char **errMsg);

#endif