# Call stack

The chain of calls that led to the current instruction: depth number, the type
(`CALL`, `RST`, `INT` or `NMI`), the caller address, and the target. Most
recent call first. With a MAP file loaded the target column shows the symbol
name instead of the address. With a source map loaded, **Called from** shows
the source line each call was made from
([The Source Debugger](../source-debugger/index.md)); for an
`INT` or `NMI` frame that is the line the interrupt interrupted. Code fetched
from a ROM or an overlay has a line only if the source map names that memory.
**Caller memory** and **Target memory** name the memory each end ran in, as it was
when the call was made, so a bank switch since does not change them; a call whose
target has not been fetched yet shows the memory predicted for it
([which memory an address is in](../index.md#which-memory-an-address-is-in)).

A frame ends when a `RET` returns to where its call (or interrupt) came from;
any other `RET` ends the frames whose return address it has passed on the stack;
an esxDOS call JNEXT services itself ends its `RST` frame. A routine that
discards its return address and leaves by a jump keeps its frame until a later
`RET` ends it.

Call tracking runs while this tab or the [Variables](16-variables.md) tab is showing, during a source Step Over
or Step Out, and while a remote client or a script asks for it; it also stays on while a source map with C
variable records is loaded. When a tab, a step or a client starts it (or a Step Back lands in a period it was off), the calls already on the stack are rebuilt
from it and marked `CALL*` or `RST*`: the rebuild misses interrupts, and stale stack data can look like a call.
(Loading such a map starts tracking without a rebuild.) Frames tracked from then on carry no mark.

When the debugger is attached to **another JNEXT or a real Next** nothing is tracked: at every stop the stack is walked and the frames found are all listed
`CALL*` (the header says so, and the note reads "rebuilt from the stack at this stop"). A word on the stack that follows no CALL is not listed, an
interrupt frame is not listed, and a routine that moved its return address is shown where the address lies now.

Clicking a row chooses the C frame the [Variables](16-variables.md) tab shows: row N is frame N + 1 (the frame the
CPU is in has no row here), and the row follows the frame chosen in the Variables tab.
