add_rules("mode.debug", "mode.release")

-- LeviBuildScript also reads target_type when it generates the runtime import library.
option("target_type")
    set_default("client")
    set_values("client", "server")
    set_showmenu(true)
    set_description("Select the BedrockOps target platform")
option_end()

local targetType = get_config("target_type") or "client"
local llVersion = "26.60.14"
local taczVersionRange = ">=1.2.0-beta.3 <2.0.0"
local bedrockThrowVersionRange = ">=1.0.2 <2.0.0"

if is_plat("windows") then
    set_toolchains("clang-cl")
end

local levimcRepoUrl = os.getenv("LEVIMC_LOCAL_REPO")
if levimcRepoUrl and os.isdir(levimcRepoUrl) then
    add_repositories("levimc-repo " .. levimcRepoUrl)
else
    add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")
end

add_requires("levilamina " .. llVersion, {configs = {target_type = targetType}})
add_requires("levibuildscript")
add_requires("nlohmann_json v3.12.0")
-- Both sides validate PNG content. Only the server also uses miniz for SGPK.
add_requires("miniz 3.1.1")
if targetType == "client" then
    add_requires("stb 2025.03.14")
    -- Windows recipe uses Schannel; keep HTTPS support client-only and do not ship another DLL.
    add_requires("libcurl 8.21.0", {system = false, configs = {shared = false, libssh2 = false, zlib = false}})

else
    add_requires("sqlite3 3.54.0+100", {system = false})
end

if not has_config("vs_runtime") then
    set_runtimes("MD")
end


if targetType == "server" then
    target("sgpk")
        set_kind("static")
        set_languages("c++23")
        set_runtimes("MD")
        add_cxflags("/W0", "/utf-8")
        add_packages("miniz")
        add_includedirs("third_party/sgpk/include")
        add_files("third_party/sgpk/src/*.cpp")
    target_end()
end

rule("gamemod.modpacker")
    after_build(function(target)
        import("core.base.json")
        local releaseVersion = json.loadfile(path.join(os.projectdir(), "version.json"))
        assert(releaseVersion and releaseVersion.version, "Missing release version metadata")
        assert(releaseVersion.leviLaminaVersion == llVersion,
               "version.json LeviLamina version does not match the SDK pin in xmake.lua")
        local major, minor, patch = llVersion:match("^(%d+)%.(%d+)%.(%d+)$")
        local revision = releaseVersion.revision
        assert(type(revision) == "number" and revision % 1 == 0 and revision >= 1 and revision <= 999,
               "version.json release revision must be an integer in 1..999")
        local baseVersion = string.format("%s.%s.%d", major, minor, tonumber(patch) * 1000 + revision)
        local baseline = assert(taczVersionRange:match("^>=(%S+) "), "Invalid TaCZ range")
        local suffix = baseline:gsub("[%.%-]", "")
        assert(releaseVersion.prerelease == suffix and releaseVersion.version == baseVersion .. "-" .. suffix,
               "version.json must match the LL revision and TaCZ baseline")
        local variables = {
            modName = "BedrockOps",
            modFile = "BedrockOps.dll",
            modVersion = releaseVersion.version,
            modBuildLoaderVersion = llVersion,
        }
        local template = "manifest-" .. targetType .. ".json"
        local manifest = io.readfile(path.join(os.projectdir(), template))
        assert(manifest, "Missing " .. template)
        manifest = manifest:gsub("%${(.-)}", function(key)
            return assert(variables[key], "Unknown manifest variable: " .. key)
        end)
        local rendered = json.decode(manifest)
        assert(rendered and rendered.platform == targetType, "Manifest targets the wrong side: " .. template)
        local taczDeps = 0
        for _, dependency in ipairs(rendered.dependencies or {}) do
            if dependency.name == "tacz" then
                taczDeps = taczDeps + 1
                assert(dependency.version == taczVersionRange, "Manifest TaCZ ABI range mismatch: " .. template)
            end
        end
        assert(taczDeps == 1, "Manifest must declare exactly one TaCZ dependency: " .. template)
        local bedrockThrowDeps = 0
        for _, dependency in ipairs(rendered.dependencies or {}) do
            if dependency.name == "BedrockThrow" then
                bedrockThrowDeps = bedrockThrowDeps + 1
                assert(dependency.version == bedrockThrowVersionRange,
                       "Manifest BedrockThrow version range mismatch: " .. template)
            end
        end
        assert(bedrockThrowDeps == 1, "Manifest must declare exactly one BedrockThrow dependency: " .. template)

        local outputdir = path.join(os.projectdir(), "bin", targetType, variables.modName)
        if os.isdir(outputdir) then
            os.tryrm(outputdir)
        end
        os.mkdir(outputdir)
        local sourcefile = target:targetfile()
        local sourcepdb = path.join(path.directory(sourcefile), path.basename(sourcefile) .. ".pdb")
        os.cp(sourcefile, path.join(outputdir, variables.modFile))
        if os.isfile(sourcepdb) then
            os.cp(sourcepdb, path.join(outputdir, path.basename(variables.modFile) .. ".pdb"))
        end
        io.writefile(path.join(outputdir, "manifest.json"), manifest)
        local langDir = path.join(os.projectdir(), "resources", "lang")
        if os.isdir(langDir) then
            os.mkdir(path.join(outputdir, "resources"))
            os.cp(langDir, path.join(outputdir, "resources", "lang"))
        end
        -- LeviLamina discovers native-mod packs in these root-level directories.
        local packsDir = path.join(os.projectdir(), "resources", "packs")
        for _, pack in ipairs({{"behavior_packs", "bedrockops_bp"}, {"resource_packs", "bedrockops_rp"}}) do
            local parent = path.join(outputdir, pack[1])
            os.mkdir(parent)
            os.cp(path.join(packsDir, pack[2]), path.join(parent, pack[2]))
        end
        if targetType == "client" then
            local licenses = path.join(outputdir, "licenses")
            os.mkdir(licenses)
            -- Static libcurl 8.21.0: carry the official curl-8_21_0 COPYING in every client package.
            os.cp(path.join(os.projectdir(), "third_party", "curl", "COPYING"), path.join(licenses, "curl.txt"))
            local assetDir = path.join(outputdir, "resources", "client")
            os.mkdir(assetDir)
            for _, folder in ipairs({"icons", "branding", "sounds"}) do
                local source = path.join(os.projectdir(), "resources", "client", folder)
                if os.isdir(source) then
                    os.cp(source, path.join(assetDir, folder))
                end
            end
        end
        cprint("${bright green}[Mod Packer]: ${reset}" .. targetType .. " mod generated to " .. outputdir)
    end)
rule_end()

rule("gamemod.embed_shop")
    on_load(function(target)
        target:add("includedirs", path.join(target:autogendir(), "shop"))
    end)
    before_build(function(target)
        import("lib.detect.find_tool")
        local python = assert(find_tool("python"), "Python is required to embed the server shop template")
        local script = path.join(os.projectdir(), "scripts", "embed-shop.py")
        local template = path.join(os.projectdir(), "resources", "server", "shop.json")
        local generated = path.join(target:autogendir(), "shop", "BedrockOpsDefaultShop.inc")
        -- Re-check content on each server build instead of relying on source timestamps.
        -- The generator does not touch an identical include, so only its consumer rebuilds when bytes change.
        os.vrunv(python.program, {"-E", script, template, generated})
    end)
rule_end()

target("BedrockOps")
    set_default(true)
    add_rules("@levibuildscript/linkrule")
    add_rules("gamemod.modpacker")
    set_kind("shared")
    set_languages("c++23")
    set_symbols("debug")

    if is_plat("windows") then
        set_toolchains("clang-cl")
        set_exceptions("cxx")
        add_defines("NOMINMAX", "UNICODE")
        -- Retain local symbols without embedding the developer checkout path in shipped DLLs.
        add_shflags("/PDBALTPATH:%_PDB%", {force = true})
        add_cxflags("/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
            "/EHs",
            "-Wno-microsoft-cast",
            "-Wno-invalid-offsetof",
            "-Wno-c++2b-extensions",
            "-Wno-microsoft-include",
            "-Wno-overloaded-virtual",
            "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers",
            "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
    end

    add_packages("levilamina", "levibuildscript", "nlohmann_json")
    add_syslinks("windowscodecs", "ole32", "bcrypt")
    add_includedirs("src-common", "third_party/tacz-sdk/include")
    add_headerfiles("src-common/**.h")

    on_load(function(target)
        local sdkDir = path.join(os.projectdir(), "third_party", "tacz-sdk")
        local library = path.join(sdkDir, "lib", targetType, "tacz.lib")
        assert(os.isfile(path.join(sdkDir, "include", "tacz", "api", "resource", "GunData.h")) and os.isfile(library),
               "Missing vendored TaCZ beta.3 headers or " .. targetType .. " import library")
        -- Link exactly the selected side's import library and relink when it changes.
        target:add("links", library)
        target:data_add("linkdepfiles", library)
    end)

    if targetType == "client" then
        add_defines("LL_PLAT_C", "GAMEMOD_CLIENT")
        add_includedirs("src-client")
        add_headerfiles("src-client/**.h")
        add_files("src-common/**.cpp", "src-client/**.cpp")
        add_packages("libcurl", "miniz", "stb")
        add_syslinks("ws2_32", "iphlpapi", "imm32", "gdi32", "user32", "xaudio2", "shell32")
    else
        add_syslinks("advapi32")
        add_defines("LL_PLAT_S", "GAMEMOD_SERVER")
        add_packages("sqlite3", "miniz")
        add_rules("gamemod.embed_shop")
        add_deps("sgpk")
        add_includedirs("third_party/sgpk/include", "third_party/hologramlib/include", "src-server")
        add_headerfiles("src-server/**.h")
        add_files("src-common/**.cpp", "src-server/**.cpp")
    end
target_end()
