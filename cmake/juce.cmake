# JUCE and clap-juce-extensions for the plugins in juce/. Only juce/CMakeLists.txt includes this,
# so a build with SP_PLUGINS=OFF never fetches them.
include(FetchContent)

# JUCE 8.0.17-security (commit dabd5ad13cd869cba41046947fffc8e5ce5cd662). Architecture section 9
# pins the 8.0.x line.
FetchContent_Declare(JUCE
	URL https://github.com/juce-framework/JUCE/archive/refs/tags/8.0.17-security.tar.gz
	URL_HASH SHA256=d37bab9f2330c50f42ba979575f6b55d5d3b23fa94221c2e57cac3abb69ac6d9
	SYSTEM
	EXCLUDE_FROM_ALL)

# clap-juce-extensions at 3837f4a (2026-11-17, clap 1.2.10). A git checkout, because GitHub's
# archive leaves out the clap and clap-helpers submodules. The commit pins both submodule SHAs.
# The patch forwards the raw CLAP track info, whose role flags the stock wrapper drops. FetchContent
# can rerun the patch step on an already patched tree, so it applies only when not yet applied.
set(sp_clap_patch ${CMAKE_CURRENT_LIST_DIR}/patches/clap-juce-extensions-track-flags.patch)
FetchContent_Declare(clap_juce_extensions
	GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
	GIT_TAG 3837f4a6ed2ab0ba46aba69ae5b7041c7c64ce74
	GIT_SUBMODULES_RECURSE TRUE
	PATCH_COMMAND git apply --reverse --check ${sp_clap_patch} 2> /dev/null || git apply ${sp_clap_patch}
	SYSTEM
	EXCLUDE_FROM_ALL)

FetchContent_MakeAvailable(JUCE clap_juce_extensions)
