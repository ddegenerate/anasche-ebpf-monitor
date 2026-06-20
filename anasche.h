#ifndef __ANASCHE_H
#define __ANASCHE_H

struct event {
    unsigned int pid;
    unsigned long long que_time;  // 排队时间 (ns)
    unsigned long long ts_ns;     // sched_switch 时刻的内核单调时间戳
    char comm[16];
};

#endif 
