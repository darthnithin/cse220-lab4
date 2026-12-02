#ifndef PREF_PCDELTA_PARAM_H
#define PREF_PCDELTA_PARAM_H
#include "globals/global_types.h"
#define DEF_PARAM(name, variable, type, func, def, const) extern const type variable;
#include "pref_pcdelta.param.def"
#undef DEF_PARAM
#endif
