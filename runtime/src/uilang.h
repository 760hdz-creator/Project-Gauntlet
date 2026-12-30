#pragma once
/* The RECOMP SETTINGS page in the launcher's language (uilang.c, GT_UILANG). */
int ui_lang(void);                 /* 0 English, 1 French, 2 German */
const char *ui_t(const char *en);  /* the text in that language (Latin-1), or en itself when there is no translation */
