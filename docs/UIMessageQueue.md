# UIMessageQueue

`UIMessageQueue::AddMessage` and `ProcessCommands` share a 64-slot message pool without synchronization, allowing concurrent UI messages to double-release a `BSFixedString` menu name ("Fader Menu" or "HUD Menu") or free payload data while a late message still sits in the queue. There is no fixed crash address: the fault lands later in whatever code reads the prematurely freed string or message data next. In one dump, another plugin's menu handler faulted at `movsx rax, byte ptr [rbx]` while hashing a freed "Fader Menu" string entry whose header had been overwritten with a 6.6 MB length.

## How to reproduce it
Producing the crash on demand is rare, whereas reproducing the race behind it is straightforward. Instrument `AddMessage` with an entry counter and run [repro/longwait.py](repro/longwait.py) to change worldspace and wait 168 hours several times. Without the fix, two threads execute inside `AddMessage` concurrently dozens of times per launch, colliding on the same pool slot and double-releasing "Fader Menu" roughly twice per run. With the fix, neither overlap occurs.

## Where I met it
Once, during a worldspace transition. In the crash dump, the `BSStringPool` entry for "Fader Menu" contained 48 bytes of a render structure because its reference count had hit zero while the UI still held pointers to it.

## Why it crashes
Menu open, close and update requests all pass through `UIMessageQueue::AddMessage`. Rather than heap-allocating every call, `UIMessageQueue` preallocates 64 `UIMessage` slots in `messagePool` alongside an index counter `poolUsed` (`+0x378`).

`AddMessage` reads `poolUsed`, assigns the target menu name into `messagePool[poolUsed]`, pushes the slot pointer onto `messages`, and increments `poolUsed` last. Assigning the new `BSFixedString` decrements the reference count of whatever string occupied that slot previously. No lock is taken.

Although `AddMessage` was written as if only one thread posts UI requests, worker threads post them too. Across one test launch, the main thread issued roughly 1,400 calls while animation jobs, HUD plugins reacting to them, and background engine workers issued roughly 300.

Whenever two threads read the same `poolUsed` value before either increments it, both target one slot and both decrement the reference count of its previous `BSFixedString`. Each collision strips an extra reference from a shared menu name. Across a single session, the reference count on "Fader Menu" fell from 5 to 1 while at least four live owners remained.

`ProcessCommands`, which reclaims all 64 slots by resetting `poolUsed` to `0` and deleting non-pooled `IUIMessageData` payloads, also runs unlocked right after the UI drains `messages`. If a worker thread pushes a message in the narrow gap between the UI's final pop and `ProcessCommands`, that message stays queued for the next frame while `ProcessCommands` deletes its `data` pointer and recycles its pool slot immediately.

## The code, with the fix in
Both function entries are hooked with 5-byte jumps so every call runs under a shared mutex (`src/fixes/UIMessageQueue.cpp`):

```cpp
std::recursive_mutex g_lock;

void AddMessageThunk(RE::UIMessageQueue* a_queue, const RE::BSFixedString& a_menu, RE::UI_MESSAGE_TYPE a_type,
    RE::IUIMessageData* a_data)
{
    const std::scoped_lock lock{ g_lock };
    g_addMessage(a_queue, a_menu, a_type, a_data);
}

void ProcessCommandsThunk(RE::UIMessageQueue* a_queue)
{
    const std::scoped_lock lock{ g_lock };
    if (a_queue->messages.size() != 0) {               // queued after the UI's last pop: keep the pool until next frame
        return;                                        //   (milestone-logged at 1, 10, 100, ...)
    }
    g_processCommands(a_queue);
}
```

The two engine functions behind those wrappers (decompiled):

```c
// SkyrimSE+1AF260 (Address Library 13631)
void UIMessageQueue::AddMessage(UIMessageQueue* queue, const BSFixedString& menu, UI_MESSAGE_TYPE type,
                                IUIMessageData* data)
{
    if (queue->poolUsed < 64) {                        // queue + 0x378
        UIMessage* msg = &queue->messagePool[queue->poolUsed];  // 1. read poolUsed, pick the slot
        msg->menu = menu;                              // 2. releases the BSFixedString msg held before
        msg->type = type;
        msg->data = data;
        msg->isPooled = true;

        msg = &queue->messagePool[queue->poolUsed];    //    (reads poolUsed a second time)
        queue->messages.Push(&msg);                    // 3. push onto the queue
        queue->poolUsed += 1;                          // 4. increment poolUsed last

        // BUG without g_lock: a second thread entering step 1 before step 4 picks the same slot and runs step 2 twice.
    }
    else {
        UIMessage* msg = new UIMessage;                // pool exhausted: heap-allocate
        msg->menu = menu;
        msg->type = type;
        msg->data = data;
        msg->isPooled = false;
        if (!queue->messages.Push(&msg)) {
            delete msg;
        }
    }
}

// SkyrimSE+FA82B0 (Address Library 82167)
void UIMessageQueue::ProcessCommands(UIMessageQueue* queue)
{
    for (uint i = 0; i < queue->poolUsed && i < 64; ++i) {
        IUIMessageData* data = queue->messagePool[i].data;
        if (data != nullptr && data->byte_9) {         // secondary pool flag
            data->byte_8 = false;                      // mark free, keep pointer
        } else {
            delete data;
            queue->messagePool[i].data = nullptr;
        }
    }
    queue->poolUsed = 0;                               // recycle all 64 slots, keeping existing menu strings

    // BUG without g_lock: this reset can interleave between steps 1 and 4 of AddMessage.
    // BUG without the messages.size() check: frees data belonging to a message pushed after the UI's last pop.
}
```

If another plugin has already placed a jump at either function's entry, `HookEntry` chains to it so that plugin executes inside `g_lock`.

## Why the fix looks like this
Guarding both functions with one mutex prevents concurrent callers from reading identical `poolUsed` indices and stops `ProcessCommands` from resetting `poolUsed` mid-push. The lock cannot deadlock. `AddMessage` acquires only the internal `messages` queue lock without invoking external callbacks, while the UI's outer processing lock is always acquired before `g_lock`, never after. Contention is negligible, averaging roughly ten waits across a full session.

Skipping `ProcessCommands` when `messages.size() != 0` preserves the pool for one frame whenever a late message arrives after the UI's drain loop, letting the next frame process the message before recycling the pool. With a test plugin posting worker-thread messages every 400 microseconds whose payload destructor checks whether its message is still queued, an unguarded reset freed live queued payloads 10 times in two minutes, versus zero with the size check. During normal play, four 168-hour waits did not trigger a late message once.

## What else I considered
Locking `AddMessage` alone still allows `ProcessCommands` on the main or loading thread to zero `poolUsed` while a worker thread is partway through filling a slot.

Using a yielding spinlock avoids kernel waits, at the cost of busy-waiting when `delete data` runs inside `ProcessCommands`. `std::recursive_mutex` showed no measurable overhead and safely handles re-entrant `AddMessage` calls from chained hooks.

Draining and re-pushing late messages around the pool reset would still recycle slots that those re-pushed pointers point into unless their payloads were deep-copied, whereas checking `messages.size()` defers the reset cleanly in one line.
