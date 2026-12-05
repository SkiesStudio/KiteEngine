#include <Kite/ImageSource.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/TextureDescriptor.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace Kite {
    namespace {
        ImageUsageHint UsageHintFromDescriptorType(std::string_view type) {
            if (type == "NormalMap") return ImageUsageHint::NormalMap;
            if (type == "Data") return ImageUsageHint::Data_Linear;
            if (type == "CubemapHDR") return ImageUsageHint::HDR;
            return ImageUsageHint::Color_sRGB;
        }
    }

    ImageSourceData LoadImageSource(const std::filesystem::path& path, const ImageDecodeOptions& options) {
        auto source = FileSystem::ResolveAssetPath(path);
        auto extension = source.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (extension == ".kitetex") {
            const auto bytes = FileSystem::ReadBinaryFile(source);
            ImageSourceData direct{};
            direct.SourceKey = "kitetex:" + source.lexically_normal().generic_string();
            direct.RequestKey = direct.SourceKey;
            direct.SourcePath = source;
            direct.Revision = ImageContentRevision(bytes);
            std::shared_ptr<DecodedImage> img;
            std::string err;
            if (!bytes.empty() && CookedTextureCodec::Deserialize(bytes, img, &err) && img) {
                direct.Image = std::move(img);
            } else {
                direct.Error = err.empty() ? "Failed decoding .kitetex image" : err;
            }
            return direct;
        }
        if (extension != ".kiteasset") {
            ImageSourceData cooked;
            if (TryLoadCookedTexture(path, options, cooked)) {
                return cooked;
            }
            return LoadRawImageSource(source, options);
        }
        static std::mutex mutex;
        static std::unordered_map<std::string, ImageSourceData> lastGood;
        const auto authoredKey = std::to_string(FileSystem::GetSourceGeneration()) + ":" + source.lexically_normal().generic_string() + "|" + ImageInterpretationKey(options);
        TextureDescriptor descriptor;
        auto effective = options;
        ImageSourceData result;
        if (!TextureDescriptor::Load(source.string(), descriptor) || descriptor.Source.empty()) result.Error = "Invalid texture descriptor";
        else {
            const ImageUsageHint descHint = UsageHintFromDescriptorType(descriptor.Type);
            effective.SRGB = options.SRGB && descriptor.GetColorSpace() == TextureColorSpace::sRGB;
            effective.GenerateMips = options.GenerateMips && descriptor.GenerateMips;
            effective.MaxResolution = options.MaxResolution ? (std::min)(options.MaxResolution, descriptor.MaxResolution ? descriptor.MaxResolution : options.MaxResolution) : descriptor.MaxResolution;
            effective.UsageHint = descHint;
            if (descHint == ImageUsageHint::NormalMap) effective.RenormalizeNormals = true;
            if (descHint == ImageUsageHint::HDR) {
                effective.ForceFloat = true;
                effective.FlipVertically = false;
                effective.SRGB = false;
            }
            if (!TryLoadCookedTexture(path, effective, result) &&
                !TryLoadCookedTexture(PathFromUtf8(descriptor.Source), effective, result)) {
                result = LoadRawImageSource(FileSystem::ResolveAssetPath(descriptor.Source), effective);
            }
            result.ImportKey = descriptor.Type + "|" + descriptor.Filter + "|" + descriptor.WrapU + "|" + descriptor.WrapV +
                "|" + descriptor.Compression + "|" + std::to_string(descriptor.Exposure) + "|" + std::to_string(descriptor.GeneratePrefilter);
        }
        std::lock_guard lock(mutex);
        result.RequestKey = authoredKey;
        if (result.Image) {
            if (!result.UsedLastGood) lastGood[authoredKey] = result;
        } else if (auto found = lastGood.find(authoredKey); found != lastGood.end()) {
            auto error = result.Error; result = found->second; result.UsedLastGood = true; result.Error = std::move(error);
        }
        if (lastGood.size() > 4096) for (auto it = lastGood.begin(); it != lastGood.end(); ++it) if (it->first != authoredKey) { lastGood.erase(it); break; }
        return result;
    }
}
