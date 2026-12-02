#ifndef PREF_FOOTPRINT_VOTE_PARAM_H
#define PREF_FOOTPRINT_VOTE_PARAM_H

#include "globals/global_types.h"
#define DEF_PARAM(name, variable, type, func, def, cnst) extern cnst type variable;
#include "pref_footprint_vote.param.def"
#undef DEF_PARAM

#endif
