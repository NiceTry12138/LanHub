// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "LanHub",
    platforms: [
        .macOS(.v13)
    ],
    products: [
        .library(name: "CLanHub", targets: ["CLanHub"]),
        .executable(name: "LanHubMac", targets: ["LanHubMac"])
    ],
    targets: [
        .target(
            name: "CLanHub",
            path: "cpp_core",
            exclude: [
                "CMakeLists.txt",
                "tests"
            ],
            sources: ["src"],
            publicHeadersPath: "include",
            cxxSettings: [
                .headerSearchPath("src")
            ]
        ),
        .executableTarget(
            name: "LanHubMac",
            dependencies: ["CLanHub"],
            path: "apps/macos/Sources",
            linkerSettings: [
                .linkedFramework("IOKit"),
                .linkedFramework("ScreenCaptureKit"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("ApplicationServices")
            ]
        )
    ],
    cxxLanguageStandard: .cxx20
)
