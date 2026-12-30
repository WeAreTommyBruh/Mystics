// Part of ps2-native-recomp, GPL-3.0-or-later.
// HD texture packs and the textures of mods in PCSX2's renderer (Settings > Graphics > HD textures; docs/MODDING.md). The files and the numbers
// textures are known by are the painter's (gs/tex_pack.hpp, gs/tex_key.hpp), so the same packs work in both. PCSX2 has packs of its own, with
// other numbers (GSTextureReplacements); those stay as they are.
//
// PCSX2's texture cache asks here for each texture it is about to make (LookupHashCache). A file is read on another thread: until then the game's
// own texture is drawn, and frame() puts the file's in its place.
#include "ps2_textures.h"

#include "GS/GS.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/HW/GSRendererHW.h"
#include "gs/tex_key.hpp"
#include "gs/tex_pack.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ps2_textures {

bool g_any = false;

struct Picture
{
	std::uint32_t width = 0, height = 0;
	std::vector<std::uint32_t> words;
	std::pair<u8, u8> alpha{0, 255};
	std::size_t bytes() const { return words.size() * 4; }
};

struct Waiting
{
	Wanted wanted;
	GSTextureCache::HashCacheKey key;
};

struct File
{
	ps2::gs::TexIndexEntry* entry = nullptr;
	std::uint64_t number = 0;
	std::uint32_t version = 0; // a file that changed on the disk is another one
	enum class State { unread, asked, ready, bad } state = State::unread;
	Picture picture;
	std::uint64_t used = 0;       // the frame it was last asked for
	std::vector<Waiting> waiting; // textures in the cache that show the game's own meanwhile
};

namespace {

constexpr std::size_t kKept = std::size_t{384} << 20;    // pictures kept in memory, to make their textures again without the disk
constexpr std::size_t kPerFrame = std::size_t{48} << 20; // and sent to the graphics card between two frames, beyond the first

struct Job
{
	File* file;
	std::uint32_t version;
	std::string path;
	bool ok = false;
	Picture picture;
};

ps2::gs::TexIndex* g_index = nullptr;
std::unordered_map<std::uint64_t, std::unique_ptr<File>> g_files;
std::size_t g_kept = 0;
std::uint64_t g_frame = 0;

// The threads that read files.
struct Readers
{
	std::mutex mutex;
	std::condition_variable wake;
	std::deque<Job> todo, done;
	std::vector<std::thread> threads;
	bool stop = false;

	void work()
	{
		std::unique_lock lock(mutex);
		for (;;)
		{
			wake.wait(lock, [this] { return stop || !todo.empty(); });
			if (stop)
				return;
			Job job = std::move(todo.front());
			todo.pop_front();
			lock.unlock();
			Picture& p = job.picture;
			job.ok = g_index->read(job.path, p.width, p.height, p.words);
			if (job.ok)
				p.alpha = GSGetRGBA8AlphaMinMax(p.words.data(), p.width, p.height, p.width * 4);
			lock.lock();
			done.push_back(std::move(job));
		}
	}

	void ask(Job job)
	{
		{
			std::lock_guard lock(mutex);
			todo.push_back(std::move(job));
			if (threads.empty())
				for (int i = 0; i < 2; i++)
					threads.emplace_back([this] { work(); });
		}
		wake.notify_one();
	}

	void close()
	{
		{
			std::lock_guard lock(mutex);
			stop = true;
		}
		wake.notify_all();
		for (std::thread& t : threads)
			t.join();
		threads.clear();
		todo.clear();
		done.clear();
		stop = false;
	}

	~Readers() { close(); }
} g_readers;

// The painter's number for the texels in the GS's memory (gpu/gpu.cpp, recover_state_vram_tex_key).
std::uint64_t texels_key(const GIFRegTEX0& TEX0, std::uint32_t w, std::uint32_t h)
{
	std::uint32_t bits;
	std::uint32_t fill = 0;
	switch (TEX0.PSM)
	{
		case PSMCT32: bits = 32; break;
		case PSMCT24: bits = 32; fill = 0x80000000u; break;
		case PSMCT16: case PSMCT16S: bits = 16; break;
		case PSMT8: case PSMT8H: bits = 8; break;
		case PSMT4: case PSMT4HL: case PSMT4HH: bits = 4; break;
		default: return 0;
	}
	const GSLocalMemory& mem = g_gs_renderer->m_mem;
	const GSLocalMemory::readPixel read = GSLocalMemory::m_psm[TEX0.PSM].rp;
	const std::uint32_t mask = TEX0.PSM == PSMCT24 ? 0xFFFFFFu : bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1u;
	return ps2::gs::content_key_of(static_cast<std::size_t>(w) * h * bits / 8, [&](std::size_t at, std::size_t count) {
		std::uint64_t v = 0;
		std::size_t texel = at * 8 / bits;
		for (std::uint32_t shift = 0; shift < count * 8; shift += bits, texel++)
		{
			const int x = static_cast<int>(texel % w), y = static_cast<int>(texel / w);
			v |= static_cast<std::uint64_t>(((mem.*read)(x, y, TEX0.TBP0, TEX0.TBW) & mask) | fill) << shift;
		}
		return v;
	});
}

void drop_picture(File& f)
{
	g_kept -= f.picture.bytes();
	f.picture = {};
	if (f.state == File::State::ready)
		f.state = File::State::unread;
}

// Room for new pictures: those not asked for the longest go, but none of the last two seconds.
void make_room()
{
	while (g_kept > kKept)
	{
		File* oldest = nullptr;
		for (const auto& [number, f] : g_files)
			if (f->state == File::State::ready && f->waiting.empty() && f->used + 120 < g_frame && (!oldest || f->used < oldest->used))
				oldest = f.get();
		if (!oldest)
			return;
		drop_picture(*oldest);
	}
}

// Half the size in both directions, each texel the middle of four.
std::vector<std::uint32_t> half(const std::uint32_t* from, std::uint32_t pitch, std::uint32_t w, std::uint32_t h)
{
	const std::uint32_t hw = std::max(w / 2, 1u), hh = std::max(h / 2, 1u);
	std::vector<std::uint32_t> to(static_cast<std::size_t>(hw) * hh);
	for (std::uint32_t y = 0; y < hh; y++)
	{
		const std::uint32_t *a = from + static_cast<std::size_t>(y * 2) * pitch, *b = h > 1 ? a + pitch : a;
		for (std::uint32_t x = 0; x < hw; x++)
		{
			const std::uint32_t x0 = x * 2, x1 = w > 1 ? x0 + 1 : x0;
			std::uint32_t texel = 0;
			for (int s = 0; s < 32; s += 8)
				texel |= (((a[x0] >> s & 255) + (a[x1] >> s & 255) + (b[x0] >> s & 255) + (b[x1] >> s & 255) + 2) / 4) << s;
			to[static_cast<std::size_t>(y) * hw + x] = texel;
		}
	}
	return to;
}

GSTexture* make(const Wanted& wanted)
{
	const Picture& p = wanted.file->picture;
	const std::uint32_t scale = p.width / wanted.width;
	const GSVector4i part = wanted.region.GetRect(wanted.width, wanted.height);
	std::uint32_t w = part.width() * scale, h = part.height() * scale;
	const std::uint32_t* from = p.words.data() + static_cast<std::size_t>(part.top * scale) * p.width + part.left * scale;
	const int levels = std::min(wanted.levels, GSDevice::GetMipmapLevelsForSize(w, h));
	GSTexture* const tex = g_gs_device->CreateTexture(w, h, levels, GSTexture::Format::Color);
	if (!tex)
		return nullptr;
	tex->Update(GSVector4i(0, 0, w, h), from, p.width * 4);
	std::vector<std::uint32_t> smaller;
	std::uint32_t pitch = p.width;
	for (int level = 1; level < levels; level++)
	{
		std::vector<std::uint32_t> next = half(from, pitch, w, h);
		smaller = std::move(next);
		from = smaller.data();
		pitch = w = std::max(w / 2, 1u);
		h = std::max(h / 2, 1u);
		tex->Update(GSVector4i(0, 0, w, h), from, pitch * 4, level);
	}
	if (levels > 1)
		tex->ClearMipmapGenerationFlag();
	return tex;
}

void take(Job& job)
{
	File& f = *job.file;
	if (f.version != job.version || f.state != File::State::asked)
		return;
	const std::uint32_t w = f.entry->orig_w, h = f.entry->orig_h;
	const Picture& p = job.picture;
	const std::uint32_t scale = job.ok ? p.width / w : 0;
	if ((scale != 1 && scale != 2 && scale != 4 && scale != 8) || p.width != w * scale || p.height != h * scale || p.width > g_gs_device->GetMaxTextureSize() ||
		p.height > g_gs_device->GetMaxTextureSize())
	{
		std::fprintf(stderr, "[gs] not used: %s (%s)\n", job.path.c_str(), job.ok ? "not 1, 2, 4 or 8 times the size of the game's texture" : "not a PNG with 8 bits a colour");
		f.state = File::State::bad;
		f.waiting.clear();
		return;
	}
	std::fprintf(stderr, "[gs] %ux texture: %s (%ux%u)\n", scale, job.path.c_str(), p.width, p.height);
	f.picture = std::move(job.picture);
	f.state = File::State::ready;
	f.used = g_frame;
	g_kept += f.picture.bytes();
}

// PS2_TEX_HOT_RELOAD=1: the files that changed since are read again.
void look_again()
{
	bool changed = false;
	for (const auto& [number, f] : g_files)
	{
		const bool was = f->entry->modified;
		g_index->check(*f->entry);
		if (!f->entry->dirty && f->entry->modified == was)
			continue;
		changed = true;
		drop_picture(*f);
		f->entry->dirty = false;
		f->state = File::State::unread;
		f->version++;
		f->waiting.clear();
	}
	if (changed)
		g_gs_renderer->PurgeTextureCache(true, false, true);
}

} // namespace

std::uint64_t Wanted::Key(std::uint64_t texels) const { return ps2::gs::mix64(texels, salt); }

void open(ps2::gs::TexIndex* index)
{
	g_readers.close();
	g_files.clear();
	g_kept = 0;
	g_index = index;
	g_any = index && !index->entries.empty();
}

bool find(const GIFRegTEX0& TEX0, GSTextureCache::SourceRegion region, int levels, Wanted& wanted)
{
	if (TEX0.TW > 10 || TEX0.TH > 10 || !g_index->sizes[TEX0.TW][TEX0.TH])
		return false;
	const int w = 1 << TEX0.TW, h = 1 << TEX0.TH;
	if (region.IsFixedTEX0(w, h))
		return false;
	std::uint64_t number = texels_key(TEX0, w, h);
	if (number <= 1)
		return false;
	auto it = g_index->entries.end();
	if (const std::uint32_t colours = GSLocalMemory::m_psm[TEX0.PSM].pal; colours != 0)
	{
		const std::uint32_t mask = TEX0.CPSM == PSMCT32 ? 0xFFFFFFFFu : TEX0.CPSM == PSMCT24 ? 0xFFFFFFu : 0xFFFFu;
		const std::uint64_t with_colours = ps2::gs::palette_key(number, colours, [&](std::uint32_t k) { return clut_entry(TEX0, k) & mask; });
		it = g_index->entries.find(with_colours);
		if (it != g_index->entries.end())
			number = with_colours;
	}
	if (it == g_index->entries.end())
		it = g_index->entries.find(number);
	if (it == g_index->entries.end() || it->second.orig_w != static_cast<std::uint32_t>(w) || it->second.orig_h != static_cast<std::uint32_t>(h))
		return false;

	std::unique_ptr<File>& slot = g_files[number];
	if (!slot)
	{
		slot = std::make_unique<File>();
		slot->entry = &it->second;
		slot->number = number;
		g_index->check(*slot->entry);
		slot->entry->dirty = false;
		slot->entry->cached_dec = 0; // not the painter's: from now on `dirty` tells that the file changed
	}
	File& f = *slot;
	if (!f.entry->modified || f.state == File::State::bad)
		return false;
	f.used = g_frame;
	wanted.file = &f;
	wanted.region = region;
	wanted.width = w;
	wanted.height = h;
	wanted.levels = levels;
	wanted.salt = ps2::gs::mix64(ps2::gs::mix64(f.number, f.version), region.bits);
	return true;
}

GSTexture* texture(const Wanted& wanted, const GSTextureCache::HashCacheKey& key, std::pair<u8, u8>* alpha)
{
	File& f = *wanted.file;
	if (f.state == File::State::ready)
	{
		*alpha = f.picture.alpha;
		if (GSTexture* const tex = make(wanted))
			return tex;
	}
	if (f.state == File::State::unread)
	{
		f.state = File::State::asked;
		g_readers.ask({&f, f.version, f.entry->active_path, false, {}});
	}
	if (f.state == File::State::asked && std::none_of(f.waiting.begin(), f.waiting.end(), [&](const Waiting& w) { return w.key == key; }))
		f.waiting.push_back({wanted, key});
	return nullptr;
}

void frame()
{
	g_frame++;
	std::size_t sent = 0;
	while (sent < kPerFrame)
	{
		Job job;
		{
			std::lock_guard lock(g_readers.mutex);
			if (g_readers.done.empty())
				break;
			job = std::move(g_readers.done.front());
			g_readers.done.pop_front();
		}
		take(job);
		File& f = *job.file;
		if (f.state != File::State::ready)
			continue;
		for (const Waiting& w : f.waiting)
		{
			// no longer in the cache: made at once when it is asked for again
			if (!g_texture_cache->HasHashCacheTexture(w.key))
				continue;
			if (GSTexture* const tex = make(w.wanted))
				g_texture_cache->InjectHashCacheTexture(w.key, tex, f.picture.alpha);
			sent += f.picture.bytes();
		}
		f.waiting.clear();
	}
	make_room();
	if (g_index->hot_reload && g_frame % 120 == 0)
		look_again();
}

} // namespace ps2_textures
