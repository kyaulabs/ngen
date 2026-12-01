from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake, CMakeDeps, CMakeToolchain, cmake_layout
from conan.tools.files import apply_conandata_patches, copy, export_conandata_patches, get, rmdir
import os


class HeadlessGameNetworkingSockets(ConanFile):
    name = "gamenetworkingsockets"
    version = "1.6.1"
    license = "BSD-3-Clause"
    homepage = "https://github.com/ValveSoftware/GameNetworkingSockets"
    description = "NGEN's headless static GameNetworkingSockets transport"
    package_type = "static-library"
    required_conan_version = ">=2.34.0"
    settings = "os", "arch", "compiler", "build_type"

    def validate(self):
        check_min_cppstd(self, 20)
        if self.settings.os != "Linux" or self.settings_build.os != "Linux" or self.settings.arch != self.settings_build.arch:
            raise ConanInvalidConfiguration("This recipe requires a native Linux build with matching protoc")

    def requirements(self):
        self.requires("openssl/3.5.9")
        self.requires("protobuf/7.36.2", options={"with_zlib": False})

    def layout(self):
        cmake_layout(self, src_folder="src")

    def export_sources(self):
        export_conandata_patches(self)

    def source(self):
        get(self, **self.conan_data["sources"][self.version], filename="gns.tar.gz", strip_root=True)
        apply_conandata_patches(self)

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()
        tc = CMakeToolchain(self)
        tc.preprocessor_definitions["STEAMNETWORKINGSOCKETS_NGEN_PKI"] = 1
        tc.cache_variables.update({
            "BUILD_STATIC_LIB": True, "BUILD_SHARED_LIB": False,
            "BUILD_TESTS": False, "BUILD_EXAMPLES": False, "BUILD_TOOLS": False,
            "ENABLE_ICE": False, "USE_STEAMWEBRTC": False,
            "USE_CRYPTO": "OpenSSL", "USE_CRYPTO25519": "OpenSSL",
            "CMAKE_TRY_COMPILE_CONFIGURATION": str(self.settings.build_type),
            "Protobuf_PROTOC_EXECUTABLE": os.path.join(self.dependencies["protobuf"].package_folder, "bin", "protoc"),
            "PROTOBUF_GENERATE_CPP_APPEND_PATH": True,
        })
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        copy(self, "LICENSE", src=self.source_folder, dst=os.path.join(self.package_folder, "licenses"))
        CMake(self).install()
        rmdir(self, os.path.join(self.package_folder, "lib", "cmake"))

    def package_info(self):
        self.cpp_info.libs = ["GameNetworkingSockets_s"]
        self.cpp_info.includedirs = ["include/GameNetworkingSockets"]
        self.cpp_info.defines = ["STEAMNETWORKINGSOCKETS_STATIC_LINK",
                                 "STEAMNETWORKINGSOCKETS_STANDALONELIB", "STEAMNETWORKINGSOCKETS_NGEN_PKI=1"]
        self.cpp_info.system_libs = ["pthread"]
        self.cpp_info.set_property("cmake_file_name", "GameNetworkingSockets")
        self.cpp_info.set_property("cmake_target_name", "GameNetworkingSockets::static")
