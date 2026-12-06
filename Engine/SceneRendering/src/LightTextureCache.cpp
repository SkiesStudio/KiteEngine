#include <Kite/LightTextureCache.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/Path.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>

namespace Kite {
    namespace {
        constexpr uint32_t kIESLUTWidth = 128u;
        constexpr uint32_t kIESLUTHeight = 32u;

        std::shared_ptr<RHI::RHITexture> UploadLUTRGBA16F(uint32_t width, uint32_t height, const uint16_t* halfRGBA, const char* debugName) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources() || !halfRGBA || width == 0u || height == 0u) return {};

            RHI::RHITextureDesc desc{};
            desc.Width = width;
            desc.Height = height;
            desc.Format = RHI::RHITextureFormat::RGBA16_FLOAT;
            desc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
            desc.DebugName = debugName;
            auto tex = std::make_shared<RHI::RHITexture>();
            if (!tex->Init(desc)) return {};

            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = halfRGBA;
            sub.sliceNum = 1u;
            sub.rowPitch = width * 4u * sizeof(uint16_t);
            sub.slicePitch = static_cast<uint64_t>(sub.rowPitch) * height;
            nri::TextureUploadDesc up{};
            up.texture = tex->GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = {
                nri::AccessBits::SHADER_RESOURCE,
                nri::Layout::SHADER_RESOURCE,
                nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER
            };
            if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return {};
            }
            return tex;
        }

        std::shared_ptr<RHI::RHITexture> UploadCookieRGBA8(uint32_t width, uint32_t height, const uint8_t* rgba, const char* debugName) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanCreateResources() || !rgba || width == 0u || height == 0u) return {};

            RHI::RHITextureDesc desc{};
            desc.Width = width;
            desc.Height = height;
            desc.Format = RHI::RHITextureFormat::RGBA8_UNORM;
            desc.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
            desc.DebugName = debugName;
            auto tex = std::make_shared<RHI::RHITexture>();
            if (!tex->Init(desc)) return {};

            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = rgba;
            sub.sliceNum = 1u;
            sub.rowPitch = width * 4u;
            sub.slicePitch = static_cast<uint64_t>(sub.rowPitch) * height;
            nri::TextureUploadDesc up{};
            up.texture = tex->GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = {
                nri::AccessBits::SHADER_RESOURCE,
                nri::Layout::SHADER_RESOURCE,
                nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER
            };
            if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
                return {};
            }
            return tex;
        }
    } // namespace

    LightTextureCache::~LightTextureCache() {
        Shutdown();
    }

    void LightTextureCache::Shutdown() {
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        const bool bindlessLive = bindless.IsInitialized();
        auto clearMap = [&](std::unordered_map<std::string, Entry>& map) {
            for (auto& [key, entry] : map) {
                if (bindlessLive && entry.BindlessHandle.IsValid()) {
                    bindless.UnregisterTextureDeferred(entry.BindlessHandle);
                }
            }
            map.clear();
        };
        clearMap(m_IESEntries);
        clearMap(m_CookieEntries);
        m_DeviceEpoch = 0ull;
        m_BindlessInitGen = 0ull;
    }

    void LightTextureCache::ValidateEpoch() {
        const uint64_t epoch = RHI::RHIDevice::Get().GetEpoch();
        const auto& bindless = RHI::RHIBindlessRegistry::Get();
        const uint64_t bindlessGen = bindless.IsInitialized() ? bindless.GetInitGeneration() : 0ull;
        if (epoch != m_DeviceEpoch || bindlessGen != m_BindlessInitGen) {
            m_IESEntries.clear();
            m_CookieEntries.clear();
            m_DeviceEpoch = epoch;
            m_BindlessInitGen = bindlessGen;
        }
    }

    uint32_t LightTextureCache::RegisterTextureEntry(std::unordered_map<std::string, Entry>& map,
                                                     const std::string& key,
                                                     std::shared_ptr<RHI::RHITexture> texture) {
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (!bindless.IsInitialized() || !texture || !texture->IsValid()) return 0u;
        const auto handle = bindless.RegisterTextureHandle(*texture);
        const uint32_t idx = bindless.ResolveTexture2DIndex(handle);
        if (!handle.IsValid() || idx == RHI::RHIBindlessRegistry::FallbackWhiteIndex) return 0u;

        Entry& entry = map[key];
        entry.DeviceEpoch = m_DeviceEpoch;
        entry.BindlessInitGen = m_BindlessInitGen;
        entry.Texture = std::move(texture);
        entry.BindlessHandle = handle;
        entry.BindlessIndex = idx;
        return idx;
    }

    uint32_t LightTextureCache::ResolveIESFile(const std::string& path) {
        if (path.empty()) return 0u;
        ValidateEpoch();
        if (const auto it = m_IESEntries.find(path); it != m_IESEntries.end()) {
            return it->second.BindlessIndex;
        }

        // Strict VFS fast-path: load pre-baked RGBA16F .kitetex from CookManifest or direct .kitetex payload.
        {
            std::shared_ptr<const DecodedImage> cookedImg;
            ImageDecodeOptions opts{};
            opts.ForceFloat = true;
            opts.UsageHint = ImageUsageHint::IES_LUT;
            ImageSourceData cookedData;
            if (TryLoadCookedTexture(PathFromUtf8(path), opts, cookedData) && cookedData.Image) {
                cookedImg = std::move(cookedData.Image);
            } else {
                std::string extLower = PathToUtf8(PathFromUtf8(path).extension());
                std::transform(extLower.begin(), extLower.end(), extLower.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                if (extLower == ".kitetex") {
                    const std::vector<uint8_t> rawKiteTex = FileSystem::ReadBinaryFile(PathFromUtf8(path));
                    std::shared_ptr<DecodedImage> deserialized;
                    if (!rawKiteTex.empty() && CookedTextureCodec::Deserialize(rawKiteTex, deserialized, nullptr)) {
                        cookedImg = std::move(deserialized);
                    } else {
                        KITE_CORE_WARN("LightTextureCache: corrupt or missing cooked IES LUT '{}'", path);
                        return 0u;
                    }
                }
            }
            if (cookedImg) {
                if (!cookedImg->IsVolume3D &&
                    cookedImg->EffectiveFormat() == CookedPixelFormat::RGBA16_FLOAT &&
                    !cookedImg->Mips.empty() &&
                    cookedImg->Mips[0].Width > 0u &&
                    cookedImg->Mips[0].Height > 0u &&
                    cookedImg->Mips[0].Pixels.size() == static_cast<size_t>(cookedImg->Mips[0].Width) * cookedImg->Mips[0].Height * 8u) {
                    const auto& mip0 = cookedImg->Mips[0];
                    auto tex = UploadLUTRGBA16F(
                        mip0.Width,
                        mip0.Height,
                        reinterpret_cast<const uint16_t*>(mip0.Pixels.data()),
                        "IESProfileLUT_Cooked");
                    return RegisterTextureEntry(m_IESEntries, path, std::move(tex));
                }
                KITE_CORE_WARN("LightTextureCache: cooked IES LUT '{}' has unexpected format or layout", path);
                return 0u;
            }
        }

        IESProfileData profile{};
        std::string err;
        if (!LoadIESProfileFile(PathFromUtf8(path), profile, &err)) {
            KITE_CORE_WARN("LightTextureCache: failed loading IES profile '{}' ({})", path, err);
            return 0u;
        }
        std::vector<uint16_t> lutHalf;
        if (!BakeIESProfileToRGBA16F(profile, kIESLUTWidth, kIESLUTHeight, lutHalf)) {
            return 0u;
        }
        auto tex = UploadLUTRGBA16F(kIESLUTWidth, kIESLUTHeight, lutHalf.data(), "IESProfileLUT");
        return RegisterTextureEntry(m_IESEntries, path, std::move(tex));
    }

    uint32_t LightTextureCache::ResolveCookieFile(const std::string& path) {
        if (path.empty()) return 0u;
        ValidateEpoch();
        if (const auto it = m_CookieEntries.find(path); it != m_CookieEntries.end()) {
            return it->second.BindlessIndex;
        }
        ImageDecodeOptions options{};
        options.FlipVertically = true;
        options.SRGB = true;
        options.GenerateMips = true;
        options.UsageHint = ImageUsageHint::Color_sRGB;
        const auto source = LoadImageSource(path, options);
        auto tex = ImageTextureCache::GetNative(source);
        if (!tex || !tex->IsValid()) {
            KITE_CORE_WARN("LightTextureCache: failed loading light cookie texture '{}'", path);
            return 0u;
        }
        return RegisterTextureEntry(m_CookieEntries, path, std::move(tex));
    }

    namespace {
        void EnsureBindlessReady() {
            auto& bindless = RHI::RHIBindlessRegistry::Get();
            auto& dev = RHI::RHIDevice::Get();
            if (!bindless.IsInitialized() && dev.CanCreateResources() && dev.GetCapabilities().IsBindlessSupported) {
                bindless.InitWithDesc({});
            }
        }
    } // namespace

    uint32_t LightTextureCache::RegisterIESFromText(const std::string& key, std::string_view iesText) {
        if (key.empty() || iesText.empty()) return 0u;
        EnsureBindlessReady();
        ValidateEpoch();
        if (const auto it = m_IESEntries.find(key); it != m_IESEntries.end()) {
            return it->second.BindlessIndex;
        }
        IESProfileData profile{};
        std::string err;
        if (!ParseIESProfileText(iesText, profile, &err)) {
            return 0u;
        }
        std::vector<uint16_t> lutHalf;
        if (!BakeIESProfileToRGBA16F(profile, kIESLUTWidth, kIESLUTHeight, lutHalf)) {
            return 0u;
        }
        auto tex = UploadLUTRGBA16F(kIESLUTWidth, kIESLUTHeight, lutHalf.data(), "IESProfileLUT_Mem");
        return RegisterTextureEntry(m_IESEntries, key, std::move(tex));
    }

    uint32_t LightTextureCache::RegisterCookieRGBA8(const std::string& key, uint32_t width, uint32_t height, const uint8_t* rgbaPixels) {
        if (key.empty() || !rgbaPixels || width == 0u || height == 0u) return 0u;
        EnsureBindlessReady();
        ValidateEpoch();
        if (const auto it = m_CookieEntries.find(key); it != m_CookieEntries.end()) {
            return it->second.BindlessIndex;
        }
        auto tex = UploadCookieRGBA8(width, height, rgbaPixels, "LightCookie_Mem");
        return RegisterTextureEntry(m_CookieEntries, key, std::move(tex));
    }

    void LightTextureCache::ResolveRenderWorldLights(RenderWorld& world) {
        if (world.DirectionalLight && world.DirectionalLight->CookieBindlessIndex == 0u &&
            !world.DirectionalLight->CookieTexturePath.empty()) {
            world.DirectionalLight->CookieBindlessIndex = ResolveCookieFile(world.DirectionalLight->CookieTexturePath);
        }
        for (auto& ad : world.AdditionalDirectionalLights) {
            if (ad.CookieBindlessIndex == 0u && !ad.CookieTexturePath.empty()) {
                ad.CookieBindlessIndex = ResolveCookieFile(ad.CookieTexturePath);
            }
        }
        for (auto& pt : world.PointLights) {
            if (pt.IESBindlessIndex == 0u && !pt.IESProfilePath.empty()) {
                pt.IESBindlessIndex = ResolveIESFile(pt.IESProfilePath);
            }
        }
        for (auto& sp : world.SpotLights) {
            if (sp.IESBindlessIndex == 0u && !sp.IESProfilePath.empty()) {
                sp.IESBindlessIndex = ResolveIESFile(sp.IESProfilePath);
            }
            if (sp.CookieBindlessIndex == 0u && !sp.CookieTexturePath.empty()) {
                sp.CookieBindlessIndex = ResolveCookieFile(sp.CookieTexturePath);
            }
        }
        for (auto& rc : world.RectLights) {
            if (rc.CookieBindlessIndex == 0u && !rc.CookieTexturePath.empty()) {
                rc.CookieBindlessIndex = ResolveCookieFile(rc.CookieTexturePath);
            }
        }
    }
} // namespace Kite
