### Overview 

I implemented a Multilevel Feedback Queue (MLFQ) scheduler. My implementation consists of a N-level queue, the exact size of which is configurable through the macro `N_FQS`, but set to either 2 or 3. Each level of queue has an increasing quantum, with the first queue having a quantum of 1Q, the second 2Q, and so on, where Q is a configurable constant in ms. The algorithm also features a priority boosting system, where after a configurable $$kQ$$, all processes are reset to the first queue. 

### Implementation 

#### Modifications to existing code 

To make implementation of a MLFQ scheduler possible, the following changes had to be made to the existing code. 

##### Timer Driver
A signifigant change to the timer driver was to have the timers effectivly function as one-shot timers that rely fully on the scheduler to re-arm. The `timer_set` function call was moved from `timer_callback` to `resume`, a function in the scheduler. Additionally a parameter was added to `resume` that allowed the timer duration to be scaled. This all works to allow variable length timers, needed by an MFLQ scheduler. 

##### Process Data 
Additionally, changes needed to be made to the `proc_t` struct to track information needed by an MLFQ scheduler. First was `proc_yield_origin_t yield_origin`. A new enum, with states `YO_NONE`, `YO_MANUAL`, and `YO_INTERRUPT`. This data is used by the scheduler to note if a process used all of its time, and should be bumped down a level, or manually yieleded, and can retain its level. 

The field `uint64 mlfq_level` was also added to show which queue the process is currently in. 

Lastly, the debugging fields `total_runtime` and `start_time`, are used to track the total number of ticks a process has been running.

#### Static Queues
To support the MLFQ structure, I implemented a queue data structure of static max size `QUEUE_MAX_SIZE`, which is asserted to be at least `N_PROC`. The queue consists of a static buffer and head/tail pointers. The implementation also contains functions for checking the queue's status, `queue_full`, `queue_empty`, `queue_front`, and `queue_back`. Along withmodifier functions, `queue_reset`, `queue_push`, and `queue_pop`.

I declared global variable queue_t `fqs[N_FQS]`. In the `init()` function, the new `proc_t` fields are initialized, and every process is pushed onto the first queue. 

#### The MLFQ Scheduler
Because of this setup work, the code for the actual MLFQ scheduler is fairly straightforward. It follows the following pattern: 

mlfq_scheduler: 
    hanle_current_proc() // adds the current process to its new queue 
    
    if time() > next_priority_boost: 
        priority_boost()
        next_priority_boost = time() + priority_boost_interval 

    new_proc = mlfq_pick_next()
    resume(new_proc, new_proc_duration)
    
The selection process functions by choosing the first process in the highest non-empty queue. 

### Results 
All tests ran for a period of 10 Priority Boosts, with Q = 50ms. 

Total Runtimes (MLFQ, 3 Levels, 32Q Priority Boost):
PID: 0, runtime: 710716835 (hello) (72.13%)
PID: 1, runtime: 188786345 (counter) (19.16%)
PID: 2, runtime: 85865874 (primecheck) (8.71%)

Total Runtimes (MLFQ, 2 Levels, 32Q Priority Boost)
PID: 0, runtime: 729578212 (hello) (74.14%)
PID: 1, runtime: 193140222 (counter) (19.63%)
PID: 2, runtime: 61316752 (primecheck) (6.23%)

Total Runtimes (MLFQ, 3 Levels, 16Q Priority Boost)
PID: 0, runtime: 322254385 (hello) (65.42%)
PID: 1, runtime: 84168207 (counter) (17.09%)
PID: 2, runtime: 86136063 (primecheck) (17.49%)

Total Runtimes (MLFQ, 3 Levels, 16Q Priority Boost) (Counter/Hello PIDs swapped)
PID: 0, runtime: 207986524 (counter) (42.37%)
PID: 1, runtime: 196781137 (hello) (40.09%)
PID: 2, runtime: 86068500 (primecheck) (17.53%)

Total Runtimes (Round Robin)
PID: 0, runtime: 5821878 (hello) (0.58%)
PID: 1, runtime: 2670862 (counter) (0.27%)
PID: 2, runtime: 991557433 (primecheck) (99.15%)

Ticks running processes per 10 priority boosts: 
MLFQ, 3 Levels, 32Q PB: 985,369,054
MLFQ, 2 Levels, 32Q PB: 984,035,186
MLFQ, 3 Levels, 16Q PB: 981,672,322
Round Robin:          1,000,050,173

Total process runtime in terms of Round Robin: 
MLFQ, 3 Levels, 32Q PB: 98.5%
MLFQ, 2 Levels, 32Q PB: 98.4%
MLFQ, 3 Levels, 16Q PB: 98.2%

### Analysis 
My MLFQ scheduler optimizes for fairness between process runtime. Specifically, it aims to prioritize processes that are not using their full time allotment, giving them priority in selection over processes that routinely use their full time window. However, this provides an opportunity for processes to game the system, by always yielding prior to an interrupt, they avoid demotion to a lower priority queue indefinitely. 

These phenomena can all be observed in the running of my scheduler. First, looking at the round robin scheduler (RR), the CPU bound `primecheck` dominates CPU time, getting over 99% of runtime. Between all MLFQ versions, `primecheck` gets between 6.23% and 17.49%. This scheduler is definitively more fair than the RR. In the RR, both I/O bound processes combined for less than 1% runtime, but now they combine for around 90%. Additionally, the least scheduled process now has at worst 6.23% runtime, compared to RR's 0.27%. 

This data also reveals the starvation flaw of MFLQ schedulers. Since `primecheck` never yields, it is always demoted when scheduled, so if the other processes always yield, it will be starved at the bottom queue, except for its first scheduling after a priority boost. One would then expect `primecheck` runtime to be inversly proportional to the priority boost quantum. This is what the data shows, as when the priority boost period is halved, `primecheck` runtime percentage almost exactly doubles. So by fine tuning the priority boost, one can minimize this problem. 

While the goal of this scheduler was to maximize fairness, it is important to discuss other metrics. 

One would expect an MLFQ scheduler to have a worse throughput than the Round Robin, as it is a more complex algorithm, and thus requires more CPU time in the scheduler to execute. This is exactly what the data supports. By tracking how much runtime is spent running processess, then comparing that to the Round Robin's data as a control, one can get an idea of how much time is spent on scheduling and setup versus process runtime. All three test cases have processes running at rates between 98.2% and 98.5% of the round robin scheduler. That decrease between the different MLFQ configurations is also interesting. The MLFQ designs with a larger priority boost period have higher runtime percentages than the MLFQ design with a lower priority boost period.

Additionally, the MLFQ scheduler has worse response/turnaround times than the round robin schedule for certain processess. In the round robin scheduler, each process was guaranteed to run at least once every `N_PROC` timer cycles. However, in the MLFQ scheduler, each process is only guaranteed to run once every priority boost cycle, which can be much longer in many situations. With the test load given and a priority boost period of 16Q, it is over 5 times longer. So while every process will run once to start the priority boost period, a processes' *second* opportunity might not occur until the next priority boost.

Lastly, in testing my data, I observed that `Hello` (65.42%) was recieving vastly more CPU time than `Counter` (17.09%). To attempt to isolate the cause of this, I changed the order that the two were stored in `proc_table`. This reduced the scheduling disparity, resulting in `Counter` being scheduled 42.37% of the time, with `Hello` being scheduled 40.09% of the time. I believe that hello recieved priority due to a combination of two factors. The process with PID0 will be scheduled first, so it will fundementally run more than PID1 if both are never demoted. `Counter` however does not benefit as much from this advantage, potentially because `Hello` more effectively games the MLFQ, allowing it to run for longer each time it is scheduler, while avoiding demotion. 

### A Bad Workload
One workload where the mlfq scheduler is a particually bad choice is one where you have one process which never uses its whole time allotment, then many other processes which always use their whole time. In this scenario, all processes will run once, then the one yielding process will be the only one scheduled until the next priority boost. 




