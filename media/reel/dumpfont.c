#include <stdio.h>
#include "ui.h"
static UiState u;
int main(int c,char**v){ui_init(&u);FILE*f=fopen(v[1],"wb");fwrite(u.font,1,2048,f);fclose(f);return 0;}
