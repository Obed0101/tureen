# 0011: Freeze the native plugin C ABI v1

Status: accepted for the v1 interface. This does not enable plugin discovery.

Use the [public header](../../runtime/include/tureen/plugin.h) and the
[plugin contract](../core/PLUGIN_SYSTEM.md#c-abi). Both tables start with
32-bit ABI and size fields. Use the platform C calling convention, natural
alignment and four-byte status values. Do not use short enums or packing.
The host table and context must remain valid through shutdown. An existing
offset or callback signature must never change. Append fields
only; check the advertised byte size before accessing an extension.

On Windows, define `TUREEN_PLUGIN_IMPLEMENTATION` when compiling the
plugin entry definition, not when compiling its consumer.

The exported C name is `tureen_plugin_entry_v1`. The Linux reference DSO
also exports its default ELF symbol version `TUREEN_1.0`. A breaking change
needs a new entry name. Do not pass C++ ownership or exceptions across it.
The reference loader opens a trusted test fixture, not a user-supplied path.
A production loader must verify the manifest hash before mapping any code.
