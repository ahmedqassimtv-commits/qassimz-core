# RHI interface surface — proposal, not approved

**Status: proposal.** This is a design note for the owner's sign-off. It is not a
decision, nothing is implemented from it, and no header exists yet. Phase 1.5
builds the foundation the RHI will sit on; the interface itself comes after the
build proves out, and it changes nothing about the stack notes' decisions
(thin RHI of our own, three backends: D3D12 on Windows, Metal on macOS, Vulkan on
Linux).

The point of writing it down now is narrower: the build gates in
`docs/build/configuration-matrix.md` assume the engine can be compiled without a
platform header, and that only holds if the interface carries no platform type.
Getting the surface roughly right before the headers exist is cheaper than
discovering the leak afterwards.

## 1. What the surface has to hold

Six object kinds, in the order a caller meets them:

| Object | Responsibility | Lifetime rule |
|---|---|---|
| `device` | Owns the adapter, creates everything else, answers capabilities (formats, limits, features). | One per process. Outlives every other object. |
| `queue` | Accepts submitted command lists, owns the fence timeline. | Created by the device; one graphics queue is the supported case. |
| `texture` | GPU image memory plus its description (format, extent, mips, usage). | Reference-counted handle; the device keeps the allocator. |
| `buffer` | GPU buffer memory plus usage (vertex, index, uniform, storage, readback). | Reference-counted handle. |
| `pipeline` | The immutable compiled state: shaders, blend, depth, vertex layout, render target formats. | Immutable after creation; created from a description, never mutated. |
| `command_list` | A recorded sequence of draws, copies and barriers, submitted as a unit. | Recorded, submitted, then reset or released; not recorded while in flight. |
| `fence` | A timeline point a caller can wait on or poll, on the CPU or the GPU. | Owned by the queue, referenced by value. |

That is the whole surface. Anything that does not fit one of these belongs in a
layer above it.

## 2. Rules the interface has to obey, whatever its final shape

1. **No platform types, no platform headers.** The header must compile with no
   `windows.h`, `d3d12.h`, `dxgi.h`, Cocoa or Metal in sight, and with no
   `_WIN32`. The header-hygiene gate enforces this by path; the interface has to
   be written so the gate can pass.
2. **No Skia types either.** Skia draws; it does not appear in this interface.
   The render layer above the RHI may hand Skia a backend texture, but that is
   that layer's business, and it is what keeps a later Graphite swap a backend
   change rather than a rewrite.
3. **Opaque handles, explicit creation, deterministic destruction.** No global
   state, no singletons, no implicit device.
4. **Errors as values.** The tree's existing result type, not exceptions, not
   asserts on recoverable failures.
5. **One thread per queue, stated in the contract.** The IPC layer already has
   `IPC_THREADING_CONTRACT.md`; the RHI needs the same kind of statement, not a
   sentence in a comment.
6. **Nothing in the interface decides a policy the backends cannot honour.** If
   D3D12 and Metal disagree about something, the interface says less.

## 3. Open questions that need the owner, not me

1. **Command list reuse.** One list per frame reset and re-recorded, or a small
   pool recorded in parallel? The second costs a pool and buys threading.
2. **Barriers.** Explicit transitions in the command list, or tracked resource
   state with the backend inserting them? Explicit is honest and more work at
   every call site; tracked is convenient and hides cost.
3. **Swapchain ownership.** Does the RHI own presentation (a `swapchain` object
   beside the six), or does the host hand the RHI a native surface and present
   itself? The host already owns the window and the WebView2 composition tree,
   which argues for the second.
4. **Where OCIO's generated shaders enter.** OCIO v2 generates GPU shaders
   itself. Whether that becomes a pipeline created through this interface, or a
   separate color pass the render layer owns, changes what `pipeline` has to
   describe.

Until these are answered, no RHI header should be written. Writing one now would
settle all four by accident.
