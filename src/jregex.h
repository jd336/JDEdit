#ifndef JDEDIT_JREGEX_H
#define JDEDIT_JREGEX_H

#include <windows.h>

#define JREGEX_MAX_GROUPS 16

typedef struct JRegex JRegex;

/* Compile a regular expression from UTF-16 pattern text.
   caseSensitive != 0 disables ASCII case folding.
   Returns NULL on syntax error and fills err with a UTF-8 message. */
JRegex *JRegex_Compile(const WCHAR *pattern, int caseSensitive,
                       char *err, int errSize);
void JRegex_Free(JRegex *rx);

/* Find the first match at or after fromPos in text[0..textLen).
   Returns 1 on match with [*matchStart,*matchEnd), 0 when not found.
   Group positions of the last successful match are available through
   JRegex_GroupStart/JRegex_GroupEnd (group 0 is the whole match). */
int JRegex_Search(JRegex *rx, const WCHAR *text, int textLen, int fromPos,
                  int *matchStart, int *matchEnd);
int JRegex_GroupCount(const JRegex *rx);
int JRegex_GroupStart(const JRegex *rx, int group);
int JRegex_GroupEnd(const JRegex *rx, int group);

#endif