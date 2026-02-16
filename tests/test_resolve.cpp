// Quick smoke test: load the resolver plugin and resolve an s3:// URI.
// Build:  g++ -std=c++17 test_resolve.cpp -o test_resolve \
//   -I$OPENUSD/include -Lbin/linux-x86_64 -ls3Resolver \
//   -L$ISAACSIM/extscache/omni.usd.libs-*/bin -lusd_ar -lusd_tf -lusd_plug -lusd_sdf \
//   -Wl,-rpath,...
// Or just use: LD_LIBRARY_PATH=... python3 -c "from pxr import Ar; ..."

#include <cstdlib>
#include <iostream>
#include <string>

#include "pxr/usd/ar/resolver.h"
#include "pxr/usd/ar/resolvedPath.h"
#include "pxr/base/plug/registry.h"
#include "pxr/base/tf/type.h"

PXR_NAMESPACE_USING_DIRECTIVE

int main(int argc, char* argv[]) {
    std::string uri = "s3://my-usd-assets/3dasset/20HouseSceneDev/SimBed.usd";
    if (argc > 1) uri = argv[1];

    std::cout << "=== S3 Resolver Smoke Test ===" << std::endl;
    std::cout << "Resolving: " << uri << std::endl;

    // Force plugin discovery
    auto& reg = PlugRegistry::GetInstance();
    std::cout << "Plugins loaded." << std::endl;

    ArResolver& resolver = ArGetResolver();
    std::cout << "Resolver obtained." << std::endl;

    // Create identifier
    std::string id = resolver.CreateIdentifier(uri);
    std::cout << "Identifier: " << id << std::endl;

    // Resolve
    ArResolvedPath resolved = resolver.Resolve(uri);
    if (resolved.IsEmpty()) {
        std::cerr << "FAILED: Resolve returned empty path." << std::endl;
        return 1;
    }

    std::cout << "Resolved to: " << resolved.GetPathString() << std::endl;
    std::cout << "SUCCESS" << std::endl;
    return 0;
}
