## Performance
| Configuration	| pi (ms)	|pong (frames/s, each of four) | Compositor (µs/frame) |
|---|---|---|---|
|Caches off (Quest 4) |3984 |3.6 |24208 |			
|Caches on, framebuffer as device memory|232 |56.8 |907 | 			
| Caches on, your framebuffer choice from Part B (if not device memory)|233 |57.5 |494 | 	
## FB Cache Decision 
I chose to make the FB non-cacheable normal memory. It reduces the overhead of device memories extremely slow write speed, without the somewhat uncessecary overhead and code complexity of cacheable FB memory.
This is implemented through a new MAIR value and a single data barrier, which is a relatively light overhead, yet it provides a real speed improvement, since the writes can be optimized by the complier and machine, prior to the barrier (resulting in copy time being nearly halved).
Additionally, since the framebuffer is currently never read by the CPU, there is no real advantage to be gained by making the FB memory cacheable. Because the framebuffer is large relative to the l2 cache on the PI 512kb, caching this memory would cause the cache to frequently flush the data cached by other parts of the OS, signifigantly impacting performance. 
In combination with the overhead to actually flush the cache after each write, a caching scheme is uncessecary, and the normal, non-cacheable memory is the best option. 
