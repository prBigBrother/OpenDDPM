#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {unsigned samples;int64_t first_match;} preset_confirmation;
// A transient target match cannot authorize wake. Any mismatch/read failure
// resets the confirmation; complete target snapshots must span at least 200 ms.
static inline bool preset_confirm(preset_confirmation *confirmation,bool matches,int64_t now){
    if(!matches){confirmation->samples=0;confirmation->first_match=0;return false;}
    if(!confirmation->samples)confirmation->first_match=now;
    return ++confirmation->samples>=2&&now-confirmation->first_match>=200000;
}
