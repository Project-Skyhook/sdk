#pragma once
namespace arenas::overhead_redirect {
using Trace = void (*)(const char* line);
// CLIENT only, exact executable guarded. Changes only eligible transient frame
// record header references before native allocation. No native binder hook is installed.
bool Install(Trace sink);
bool Remove();
}
