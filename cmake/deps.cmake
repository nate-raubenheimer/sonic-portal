# Third-party dependencies, each pinned by release tag and archive SHA-256.
include(FetchContent)

# Catch2 v3.16.1 (commit 08092139210881f01a34e60c5f2fd6afa0ea4024)
FetchContent_Declare(Catch2
	URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
	URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d)

# nlohmann/json v3.12.0 (commit 55f93686c01528224f448c19128836e7df245f72)
FetchContent_Declare(nlohmann_json
	URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
	URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa)

FetchContent_MakeAvailable(Catch2 nlohmann_json)
