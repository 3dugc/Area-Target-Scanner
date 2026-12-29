#pragma once
#include "Projected.h"
#include "RecoveryPolicy.h"
namespace atx::balance {
enum class Shortcut { None, StrongFit, Flat };
inline Shortcut choose(const Response& x,const local::Result& local,recovery::Retry next) {
    if(next==recovery::Retry::None)return Shortcut::None;
    const auto& c=local.best;
    if(c.accepted && c.n>=40 && c.quality>=20 && c.strong>=4 && c.angle<=.4)
        return Shortcut::StrongFit;
    if(next==recovery::Retry::Shift && !x.proposals && x.retry &&
       x.first.n>=20 && x.second.n>=20 && !x.first.off && !x.second.off)
        return Shortcut::Flat;
    return Shortcut::None;
}
}
