## Kernel File Race 

### The Race 
The data race was occuring on the offset field in `file_t`. Since file reads/write rely on the offset to start their reads and since the processes can block in the middle of a read, this could lead to a race as multiple reads/write changed or read `offset`.

| Process A | Process B | Offset |
| --- | --- | --- |
| `vfs_write` (offset 0) | | 0| 
| blocks on myfs sleeplock | | 0| 
| | `vfs_write` (offset 0) | | 0| 
| | blocks on myfs sleeplock | 0| 
| does write to disk | | 0| 
| updates `f->offset` to 128 | | 128|
| | does write to disk (still at offset 0) | 128| 
| | updates `f->offset` to 256 | 256|

Even though `f->offset` was bumped for both writes, because they started at the same place, Process A's write was overridden, and the next 128 bytes are garbage.
A similar thing could happen for `file_read`, where two read calls read the same chunk of data, then skip the next chunk. 
Even though `file_lseek` does not block, it still needs the lock so that it doesn't modify the offset in the middle of a write.

### The Lock 
By locking every change to `offset` by the kernel, this prevents an offset changing once an operation that modifies it has started. In the example above, once process A first calls `file_write`, the kernel will take the lock, so Process B cannot begin its operations until the write finishes. 

### Polling 
If the filesystem was completely Polled, this removes the need for such a lock. This is because any calls to `block()` is the filesystem code are never reached. The SD card driver will never block, therefore every filesystem operation is completed in one go. Even though there are still locks on the `vfs` and `myfs`, they will be taken. This would change however, with a polled driver and multiple processers as the race is prevented not specifically by the polling, but by the fact that it removes the concurrency from the system.  
