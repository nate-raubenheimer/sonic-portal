#!/bin/bash
# Copies ~/JUCE into juce-patched/ and adds a hook that forwards the full VST3
# IInfoListener attribute list (index, namespace, plugin location, UID) to the probe.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="${JUCE_DIR:-$HOME/JUCE}"
DST="$HERE/juce-patched"
F="$DST/modules/juce_audio_plugin_client/juce_audio_plugin_client_VST3.cpp"
if ! { [ -f "$F" ] && grep -q spProbeChannelContext "$F"; }; then
rsync -a --delete --exclude .git --exclude examples --exclude '*.app' --exclude docs "$SRC/" "$DST/"
python3 - "$F" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
anchor="                if (MessageManager::getInstance()->isThisTheMessageThread())\n                    instance->updateTrackProperties (trackProperties);"
assert anchor in s
hook="                spProbeChannelContext (instance, list);\n\n"
s=s.replace(anchor, hook+anchor,1)
decl="    tresult PLUGIN_API setChannelContextInfos (Vst::IAttributeList* list) override"
s=s.replace(decl, "    static void spProbeChannelContext (AudioProcessor* p, Vst::IAttributeList* l) { if (::spProbeChannelContextHook != nullptr) ::spProbeChannelContextHook (p, l); }\n"+decl,1)
# global weak hook declaration near top (after first namespace juce {)
s=s.replace("namespace juce\n{", "namespace juce { class AudioProcessor; }\nnamespace Steinberg { namespace Vst { class IAttributeList; } }\nextern \"C++\" void spProbeChannelContextHook (juce::AudioProcessor*, Steinberg::Vst::IAttributeList*) __attribute__((weak));\nnamespace juce\n{",1)
open(p,"w").write(s)
PY
echo "patched $F"
fi

# CLAP via clap-juce-extensions, with a hook that forwards the raw clap_track_info flags (master/bus/return).
CJE="$HERE/clap-juce-extensions"
[ -d "$CJE" ] || git clone --depth 1 --recurse-submodules --shallow-submodules https://github.com/free-audio/clap-juce-extensions.git "$CJE"
W="$CJE/src/wrapper/clap-juce-wrapper.cpp"
if ! grep -q spProbeClapTrackFlags "$W"; then
python3 - "$W" <<'PY'
import sys
p=sys.argv[1]; s=open(p).read()
a="            processor->updateTrackProperties(juceTrackInfo);"
assert a in s
s=s.replace(a,"            if (spProbeClapTrackFlags != nullptr) spProbeClapTrackFlags(processor.get(), (unsigned long long) clapTrackInfo.flags, clapTrackInfo.name);\n"+a,1)
s="namespace juce { class AudioProcessor; }\nextern \"C++\" void spProbeClapTrackFlags(juce::AudioProcessor*, unsigned long long, const char*) __attribute__((weak));\n"+s
open(p,"w").write(s)
PY
echo "patched $W"
fi
