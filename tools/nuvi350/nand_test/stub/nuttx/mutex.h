#pragma once
typedef int mutex_t;
#define NXMUTEX_INITIALIZER 0
void sim_lock(int on);
#define nxmutex_lock(m)   ((void)(m), sim_lock(1))
#define nxmutex_unlock(m) ((void)(m), sim_lock(0))
