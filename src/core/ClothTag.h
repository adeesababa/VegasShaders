#pragma once

// Lightweight read-only texture path classifier for cloth materials (material class 3: MaterialSSS / WorldSurface / SunSheen / PTClothSheen).
// Replaces the retired ClothWind runtime with zero D3D/hook/settings state.
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include "LeanHooks.h"

namespace ClothTag {

	struct TexVerdict : std::pair<std::string, bool> {
		unsigned Tag = 0;
		TexVerdict() = default;
		TexVerdict(std::string path, bool verdict) : std::pair<std::string, bool>(std::move(path), verdict) {}
		TexVerdict(std::pair<std::string, bool>&& from) : std::pair<std::string, bool>(std::move(from)) {}
	};

	inline std::unordered_map<const void*, TexVerdict> ByTexture;

	inline std::string Norm(const char* in) {
		std::string o(in ? in : "");
		for (char& c : o) { c = (char)tolower((unsigned char)c); if (c == '/') c = '\\'; }
		return o;
	}

	inline bool Letter(const std::string& p, size_t i) {
		return i < p.size() && p[i] >= 'a' && p[i] <= 'z';
	}

	inline bool KeywordIn(const std::string& p, const char* w) {
		const size_t len = strlen(w);
		for (size_t at = p.find(w); at != std::string::npos; at = p.find(w, at + 1)) {
			if (len > 4) return true;
			size_t end = at + len;
			if (end < p.size() && p[end] == 's' && !Letter(p, end + 1)) end++;
			if (!Letter(p, end)) return true;
		}
		return false;
	}

	inline bool ExcludedPart(const std::string& p) {
		static const char* const kExcludeParts[] = {
			"hat", "helmet", "head", "hair", "glove", "boot", "shoe", "mask",
			"goggle", "hand", "body", "beard", "mouth", "teeth", "eyes"
		};
		const size_t slash = p.find_last_of('\\');
		const std::string file = p.substr(slash == std::string::npos ? 0 : slash + 1);
		for (size_t i = 0; i < file.size();) {
			if (!Letter(file, i)) { i++; continue; }
			size_t j = i;
			while (Letter(file, j)) j++;
			const std::string word = file.substr(i, j - i);
			for (const char* x : kExcludeParts) {
				const size_t xlen = strlen(x);
				if (xlen >= 4
					? word.find(x) != std::string::npos
					: (word.size() >= xlen && (word.compare(word.size() - xlen, xlen, x) == 0 ||
						(word.back() == 's' && word.size() > xlen && word.compare(word.size() - 1 - xlen, xlen, x) == 0))))
					return true;
			}
			i = j;
		}
		return false;
	}

	// Self-contained read-only cloth texture path check.
	inline bool IsClothTexturePath(const char* path) {
		if (!path || !path[0]) return false;
		static const char* const kKeywords[] = {
			"cape", "cloak", "duster", "coat", "flag", "banner", "curtain", "drape",
			"tarp", "poncho", "robe", "scarf", "shawl", "tent",
			"lucassimms\\outfit", "mysteriousstranger\\outfit", "rangerarmor\\nv_ranger",
			"rangerpatrol", "rileysranger\\outfit", "oasisdruid\\outfit",
			"wastelanddoctor01\\outfit", "projectpuritydoctor\\outfit", "bosscribe\\outfit",
			"arcadesdoctor", "combatranger", "riotgear"
		};
		static const char* const kExclude[] = {
			"scape", "probe", "microbe", "wardrobe", "drobe", "content", "intent",
			"extent", "patent", "potent", "latent", "flagpole", "flagstone", "pole", "stone",
			"gore\\", "meatcap", "creatures\\"
		};
		const std::string p = Norm(path);
		bool hit = false;
		for (const char* w : kKeywords) if (KeywordIn(p, w)) { hit = true; break; }
		if (!hit) return false;
		for (const char* x : kExclude) if (p.find(x) != std::string::npos) return false;
		return !ExcludedPart(p);
	}

	inline bool ClassifyTexture(const NiSourceTexture* diffuse) {
		if (!diffuse || !diffuse->ddsPath1) return false;
		auto known = ByTexture.find(diffuse);
		if (known != ByTexture.end() && (LeanHooks::On ? LeanHooks::TexSame(known->second.Tag, known->second.first, diffuse->ddsPath1) : known->second.first == diffuse->ddsPath1))
			return known->second.second;
		if (ByTexture.size() >= 4096) ByTexture.clear();
		const bool cloth = IsClothTexturePath(diffuse->ddsPath1);
		ByTexture[diffuse] = { std::string(diffuse->ddsPath1), cloth };
		return cloth;
	}
}
