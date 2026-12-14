// Recomputes the golden picks of step 4 (spec 26 §11) with the integer core of the DLL and compares every value.
//
//     step4_harness <golden folder> <output file>
//
// The folder holds types.bin, golden.bin and the two model files that golden.bin names, all written by the trainer's
// step4_golden tool (crates/trainer-core/examples/step4_golden.rs, which describes the format). The output file has
// one line per check and per pick and is the same for every build; the timings go only to the console. The exit code
// is 0 only if everything matches.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <array>
#include <string>
#include <algorithm>
#include <chrono>

#include "../NeuralAI.Step4Core.inl"

using namespace Step4Core;

namespace
{
	constexpr uint32_t NotStored = 0xFFFFFFFFu;
	constexpr uint8_t KindStored = 0;
	constexpr uint8_t KindError = 2;

	// Refusal flags of the golden file.
	constexpr uint8_t FlagNoTable = 1;
	constexpr uint8_t FlagNoStamps = 2;
	constexpr uint8_t FlagOtherSignature = 4;
	constexpr uint8_t FlagCheckBytes = 8;
	constexpr uint8_t FlagNullBytes = 16;

	bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& bytes)
	{
		FILE* pFile = std::fopen(path.c_str(), "rb");
		if (!pFile)
			return false;

		bytes.clear();
		uint8_t buffer[65536];
		size_t read = 0;
		while ((read = std::fread(buffer, 1, sizeof(buffer), pFile)) > 0)
			bytes.insert(bytes.end(), buffer, buffer + read);

		const bool good = std::ferror(pFile) == 0;
		std::fclose(pFile);
		return good;
	}

	// Reads the golden file in order; a read past the end sets Bad and gives zeros.
	class GoldenReader
	{
	public:
		explicit GoldenReader(const std::vector<uint8_t>& bytes) : Bytes(bytes)
		{ }

		const uint8_t* Take(size_t count)
		{
			static const uint8_t zeros[64] = { };
			if (count > this->Bytes.size() - this->At)
			{
				this->Bad = true;
				return count <= sizeof(zeros) ? zeros : nullptr;
			}

			const uint8_t* pAt = this->Bytes.data() + this->At;
			this->At += count;
			return pAt;
		}

		uint8_t U8()
		{
			return *this->Take(1);
		}

		uint16_t U16()
		{
			return ReadU16(this->Take(2));
		}

		int16_t I16()
		{
			return ReadI16(this->Take(2));
		}

		uint32_t U32()
		{
			return ReadU32(this->Take(4));
		}

		int32_t I32()
		{
			return ReadI32(this->Take(4));
		}

		uint64_t U64()
		{
			return ReadU64(this->Take(8));
		}

		int64_t I64()
		{
			return static_cast<int64_t>(ReadU64(this->Take(8)));
		}

		void Skip(size_t count)
		{
			while (count > 0)
			{
				const size_t step = count < 64 ? count : 64;
				this->Take(step);
				count -= step;
			}
		}

		bool Bad = false;

	private:
		const std::vector<uint8_t>& Bytes;
		size_t At = 0;
	};

	// Counts the differences, writes the first ones to the console and to the output file.
	class Report
	{
	public:
		explicit Report(FILE* pOut) : Out(pOut)
		{ }

		void Line(const char* pText)
		{
			std::fputs(pText, this->Out);
			std::fputc('\n', this->Out);
		}

		void Differ(const char* pWhat, long long expected, long long found)
		{
			++this->Differences;
			if (this->Differences > 200)
				return;

			char line[512];
			std::snprintf(line, sizeof(line), "difference %s: expected %lld, found %lld", pWhat, expected, found);
			this->Line(line);
			if (this->Differences <= 40)
				std::printf("%s\n", line);
		}

		bool Same(const char* pWhat, long long expected, long long found)
		{
			if (expected == found)
				return true;

			this->Differ(pWhat, expected, found);
			return false;
		}

		long long Differences = 0;

	private:
		FILE* Out;
	};

	struct StaticGold
	{
		uint8_t Error;
		std::array<int64_t, StaticWidth> Raw;
		std::array<int32_t, StaticWidth> Rows;
		uint64_t Key;
	};

	struct ModelGold
	{
		uint8_t Queue;
		std::string Name;
		uint64_t FileFnv, FeatureHash, Seed;
		uint32_t BestEpoch, TemperatureBits;
		int32_t TauQ16;
		uint32_t FactoryCount;
		std::vector<StaticGold> Statics;
		std::vector<uint8_t> File;
		Model Loaded;
	};

	struct PickGold
	{
		uint8_t ModelQueue, Kind;
		uint32_t Match, Pick;
		PickView View;
		std::vector<Candidate> Candidates;
		std::vector<RecentPick> Recent;
		uint8_t Error;
		int32_t Index, ConfidenceQ16;
		std::vector<int64_t> RawSituation, RawDynamic;
		std::vector<int32_t> Situation, RowsDynamic, Scores;
		int32_t SchoolIndex;
		uint32_t SchoolConfidenceBits;
	};

	PickView EmptyView(uint8_t queue)
	{
		PickView view {};
		view.Queue = queue;
		return view;
	}

	uint64_t TraceFnv(const Trace& trace, const Answer& answer)
	{
		uint64_t hash = Fnv1a64(&answer.Index, sizeof(answer.Index));
		hash = Fnv1a64(&answer.ConfidenceQ16, sizeof(answer.ConfidenceQ16), hash);
		hash = Fnv1a64(&answer.Error, sizeof(answer.Error), hash);
		hash = Fnv1a64(trace.RawSituation.data(), trace.RawSituation.size() * sizeof(int64_t), hash);
		hash = Fnv1a64(trace.Situation.data(), trace.Situation.size() * sizeof(int32_t), hash);
		hash = Fnv1a64(trace.RawCandidates.data(), trace.RawCandidates.size() * sizeof(int64_t), hash);
		hash = Fnv1a64(trace.Rows.data(), trace.Rows.size() * sizeof(int32_t), hash);
		return Fnv1a64(trace.Scores.data(), trace.Scores.size() * sizeof(int32_t), hash);
	}

	int64_t UnitValue(uint32_t operation, int64_t a, int64_t b, bool& known)
	{
		known = true;
		switch (operation)
		{
		case 1:
			return Ln16(a);
		case 2:
			return Exp2NegQ30(a);
		case 3:
			return RoundShift(a, static_cast<int>(b));
		case 4:
			return RoundDivide(a, b);
		case 5:
			return FloatToQ16(static_cast<uint32_t>(a));
		case 6:
			return Divide(a, MakeDivisor(static_cast<uint32_t>(b)));
		case 7:
			return DrawValue(static_cast<uint32_t>(a), static_cast<uint8_t>(a >> 32), static_cast<uint8_t>(a >> 40),
				static_cast<uint32_t>(b));
		case 8:
			return GoesToNetwork(static_cast<uint16_t>(a), static_cast<int>(b)) ? 1 : 0;
		case 9:
			return ConfidenceBucket(static_cast<int32_t>(a));
		case 10:
			return IsSure(static_cast<int32_t>(a), static_cast<int32_t>(b)) ? 1 : 0;
		case 11:
			return SignedLog(a);
		case 12:
			return SaturateInt32(a);
		case 13:
		{
			uint8_t bytes[8];
			for (int i = 0; i < 8; ++i)
				bytes[i] = static_cast<uint8_t>(static_cast<uint64_t>(a) >> (8 * i));

			return static_cast<int64_t>(Fnv1a64(bytes, 8, static_cast<uint64_t>(b)));
		}
		case 14:
			return static_cast<int64_t>(Mix64(static_cast<uint64_t>(a)));
		default:
			known = false;
			return 0;
		}
	}

	void ReadView(GoldenReader& reader, PickGold& pick)
	{
		pick.View = PickView {};
		pick.View.Queue = reader.U8();
		pick.View.Difficulty = reader.U8();
		pick.View.Archetype = reader.U8();
		pick.View.Expert = reader.U8();
		pick.View.Policy = reader.U8();
		reader.Skip(3);
		pick.View.Money = reader.I32();
		pick.View.Conditions = reader.U32();
		pick.View.Frame = reader.U32();
		const uint8_t* pInputs = reader.Take(InputCount);
		if (pInputs)
			std::memcpy(pick.View.Inputs, pInputs, InputCount);

		const uint32_t count = reader.U32();
		if (count > 1000)
		{
			reader.Bad = true;
			return;
		}

		pick.Candidates.resize(count);
		for (auto& candidate : pick.Candidates)
		{
			candidate.TypeIndex = reader.I16();
			candidate.Flags = reader.U8();
			reader.Skip(1);
			candidate.Owned = reader.U16();
			reader.Skip(2);
		}

		pick.View.Candidates = pick.Candidates.data();
		pick.View.Count = static_cast<int>(count);

		// The recent picks, oldest first: as the trainer computed them from the stored file, not from a DLL's list. A
		// count above the core's limit is kept, so that the core refuses it.
		const uint32_t recentCount = reader.U32();
		if (recentCount > 16)
		{
			reader.Bad = true;
			return;
		}

		pick.Recent.resize(recentCount);
		for (auto& recent : pick.Recent)
		{
			recent.FinalType = reader.I16();
			reader.Skip(2);
			recent.Frame = reader.U32();
		}

		pick.View.Recent = pick.Recent.empty() ? nullptr : pick.Recent.data();
		pick.View.RecentCount = static_cast<int>(recentCount);
	}

	void ReadPick(GoldenReader& reader, PickGold& pick)
	{
		pick.ModelQueue = reader.U8();
		pick.Kind = reader.U8();
		reader.Skip(2);
		pick.Match = reader.U32();
		pick.Pick = reader.U32();
		ReadView(reader, pick);
		pick.Error = reader.U8();
		reader.Skip(3);
		pick.Index = reader.I32();
		pick.ConfidenceQ16 = reader.I32();
		pick.SchoolIndex = -1;
		pick.SchoolConfidenceBits = 0;
		if (pick.Error != ErrorNone || reader.Bad)
			return;

		const size_t count = pick.Candidates.size();
		pick.RawSituation.resize(SituationWidth);
		for (auto& value : pick.RawSituation)
			value = reader.I64();

		pick.Situation.resize(SituationWidth);
		for (auto& value : pick.Situation)
			value = reader.I32();

		pick.RawDynamic.resize(count * DynamicWidth);
		for (auto& value : pick.RawDynamic)
			value = reader.I64();

		pick.RowsDynamic.resize(count * DynamicWidth);
		for (auto& value : pick.RowsDynamic)
			value = reader.I32();

		pick.Scores.resize(count);
		for (auto& value : pick.Scores)
			value = reader.I32();

		pick.SchoolIndex = reader.I32();
		pick.SchoolConfidenceBits = reader.U32();
	}

	// Compares one answer and its trace with the golden values.
	void ComparePick(Report& report, const PickGold& pick, const ModelGold& model, const Answer& answer, const Trace& trace)
	{
		char what[160];
		std::snprintf(what, sizeof(what), "q%u kind %u match %d pick %u", pick.ModelQueue, pick.Kind,
			pick.Match == NotStored ? -1 : static_cast<int>(pick.Match), pick.Pick);
		std::string base = what;
		auto label = [&base](const char* pPart, size_t at) -> std::string
		{
			char text[64];
			std::snprintf(text, sizeof(text), " %s %zu", pPart, at);
			return base + text;
		};

		report.Same((base + " error").c_str(), pick.Error, answer.Error);
		report.Same((base + " index").c_str(), pick.Index, answer.Index);
		report.Same((base + " confidence").c_str(), pick.ConfidenceQ16, answer.ConfidenceQ16);
		if (pick.Error != ErrorNone || answer.Error != ErrorNone)
			return;

		const size_t count = pick.Candidates.size();
		if (!report.Same((base + " trace size").c_str(), static_cast<long long>(count * CandidateWidth),
			static_cast<long long>(trace.RawCandidates.size())) || trace.RawSituation.size() != SituationWidth
			|| trace.Situation.size() != SituationWidth || trace.Rows.size() != count * CandidateWidth
			|| trace.Scores.size() != count)
		{
			report.Differ((base + " trace shape").c_str(), 0, 1);
			return;
		}

		for (size_t c = 0; c < SituationWidth; ++c)
		{
			if (trace.RawSituation[c] != pick.RawSituation[c])
				report.Differ(label("raw situation", c).c_str(), pick.RawSituation[c], trace.RawSituation[c]);

			if (trace.Situation[c] != pick.Situation[c])
				report.Differ(label("situation", c).c_str(), pick.Situation[c], trace.Situation[c]);
		}

		for (size_t i = 0; i < count; ++i)
		{
			const StaticGold& statics = model.Statics[static_cast<size_t>(pick.Candidates[i].TypeIndex)];
			for (size_t c = 0; c < CandidateWidth; ++c)
			{
				const size_t at = i * CandidateWidth + c;
				const bool isStatic = c < StaticWidth;
				const int64_t raw = isStatic ? statics.Raw[c] : pick.RawDynamic[i * DynamicWidth + c - StaticWidth];
				const int32_t row = isStatic ? statics.Rows[c] : pick.RowsDynamic[i * DynamicWidth + c - StaticWidth];
				if (trace.RawCandidates[at] != raw)
					report.Differ(label("raw candidate value", at).c_str(), raw, trace.RawCandidates[at]);

				if (trace.Rows[at] != row)
					report.Differ(label("candidate row value", at).c_str(), row, trace.Rows[at]);
			}

			if (trace.Scores[i] != pick.Scores[i])
				report.Differ(label("score", i).c_str(), pick.Scores[i], trace.Scores[i]);
		}
	}

	double Microseconds(std::chrono::steady_clock::duration duration)
	{
		return std::chrono::duration<double, std::micro>(duration).count();
	}
}

int main(int argc, char** argv)
{
	if (argc != 3)
	{
		std::printf("usage: step4_harness <golden folder> <output file>\n");
		return 2;
	}

	const std::string folder = argv[1];
	FILE* pOut = std::fopen(argv[2], "wb");
	if (!pOut)
	{
		std::printf("cannot write %s\n", argv[2]);
		return 2;
	}

	Report report(pOut);
	char line[512];
	report.Line("step4 harness 2");

	std::vector<uint8_t> types;
	std::vector<uint8_t> golden;
	if (!ReadWholeFile(folder + "\\types.bin", types) || !ReadWholeFile(folder + "\\golden.bin", golden))
	{
		std::printf("cannot read types.bin or golden.bin in %s\n", folder.c_str());
		std::fclose(pOut);
		return 2;
	}

	GoldenReader reader(golden);
	const uint8_t* pMagic = reader.Take(8);
	if (!pMagic || std::memcmp(pMagic, "STP4GOLD", 8) != 0 || reader.U32() != 2)
	{
		std::printf("golden.bin is not a golden file of version 2\n");
		std::fclose(pOut);
		return 2;
	}

	char stamp[17] = { };
	std::memcpy(stamp, reader.Take(16), 16);
	const uint64_t signature = reader.U64();
	const uint64_t typesFnv = reader.U64();
	const uint64_t indexSpace = reader.U64();

	// The type table.
	TypeTable table;
	const bool parsed = table.Parse(types.data(), types.size());
	report.Same("table parse", 1, parsed ? 1 : 0);
	report.Same("table FNV", static_cast<long long>(typesFnv), static_cast<long long>(Fnv1a64(types.data(), types.size())));
	report.Same("table index space", static_cast<long long>(indexSpace), static_cast<long long>(table.IndexSpace()));
	std::snprintf(line, sizeof(line), "table %016llx kinds %d %d %d %d", static_cast<unsigned long long>(table.IndexSpace()),
		table.CountOfKind(0), table.CountOfKind(1), table.CountOfKind(2), table.CountOfKind(3));
	report.Line(line);
	const TypeTable emptyTable {};

	// The models, their headers and the static part of every type.
	const char* stamps[] = { stamp };
	const uint32_t modelCount = reader.U32();
	std::vector<ModelGold> models(modelCount < 8 ? modelCount : 0);
	for (auto& model : models)
	{
		model.Queue = reader.U8();
		reader.Skip(3);
		char name[65] = { };
		std::memcpy(name, reader.Take(64), 64);
		model.Name = name;
		model.FileFnv = reader.U64();
		model.FeatureHash = reader.U64();
		model.Seed = reader.U64();
		model.BestEpoch = reader.U32();
		model.TemperatureBits = reader.U32();
		model.TauQ16 = reader.I32();
		model.FactoryCount = reader.U32();
		const uint32_t typeCount = reader.U32();
		model.Statics.resize(typeCount < 40000 ? typeCount : 0);
		for (auto& statics : model.Statics)
		{
			statics.Error = reader.U8();
			reader.Skip(3);
			for (auto& value : statics.Raw)
				value = reader.I64();

			for (auto& value : statics.Rows)
				value = reader.I32();

			statics.Key = reader.U64();
		}

		const bool fileRead = ReadWholeFile(folder + "\\" + model.Name, model.File);
		report.Same("model file read", 1, fileRead ? 1 : 0);
		report.Same("model CheckBytes", RefusalNone, CheckBytes(model.File.data(), model.File.size(), model.FileFnv));
		const Refusal refusal = model.Loaded.Load(model.File.data(), model.File.size(), model.Queue, stamps, 1, signature, table);
		report.Same("model load", RefusalNone, refusal);
		const ModelHeader& head = model.Loaded.Header();
		report.Same("model stamp", 0, std::strcmp(head.Stamp, stamp));
		report.Same("model rules signature", static_cast<long long>(signature), static_cast<long long>(head.RulesSignature));
		report.Same("model index space", static_cast<long long>(indexSpace), static_cast<long long>(head.IndexSpace));
		report.Same("model feature hash", static_cast<long long>(model.FeatureHash), static_cast<long long>(head.FeatureHash));
		report.Same("model seed", static_cast<long long>(model.Seed), static_cast<long long>(head.Seed));
		report.Same("model queue", model.Queue, head.Queue);
		report.Same("model variant", 0, head.Variant);
		report.Same("model best epoch", model.BestEpoch, head.BestEpoch);
		report.Same("model temperature", model.TemperatureBits, head.TemperatureBits);
		report.Same("model tau", model.TauQ16, head.TauQ16);
		report.Same("model factory count", model.FactoryCount, head.FactoryCount);
		report.Same("model type count", table.CountOfKind(model.Queue == QueueInfantry ? KindInfantry : KindUnit),
			static_cast<long long>(model.Statics.size()));

		long long before = report.Differences;
		const int kind = model.Queue == QueueInfantry ? KindInfantry : KindUnit;
		for (size_t type = 0; type < model.Statics.size(); ++type)
		{
			const StaticGold& statics = model.Statics[type];
			uint64_t key = 0;
			char keyWhat[96];
			std::snprintf(keyWhat, sizeof(keyWhat), "q%u trait key of type %zu", model.Queue, type);
			report.Same(keyWhat, 1, table.KeyOfKind(kind, static_cast<int>(type), key) ? 1 : 0);
			report.Same(keyWhat, static_cast<long long>(statics.Key), static_cast<long long>(key));

			Candidate candidate { static_cast<int16_t>(type), 0, 0 };
			PickView view = EmptyView(model.Queue);
			view.Candidates = &candidate;
			view.Count = 1;
			Runner runner;
			Trace trace;
			const Answer answer = runner.Run(model.Loaded, table, view, &trace);
			char what[96];
			std::snprintf(what, sizeof(what), "q%u static of type %zu", model.Queue, type);
			if (!report.Same(what, statics.Error, answer.Error) || answer.Error != ErrorNone)
				continue;

			for (size_t c = 0; c < StaticWidth; ++c)
			{
				report.Same(what, statics.Raw[c], trace.RawCandidates[c]);
				report.Same(what, statics.Rows[c], trace.Rows[c]);
			}
		}

		std::snprintf(line, sizeof(line), "model q%u %s bytes %zu feature %016llx tau %d temperature %08x statics %zu differences %lld",
			model.Queue, model.Name.c_str(), model.File.size(), static_cast<unsigned long long>(head.FeatureHash), head.TauQ16,
			head.TemperatureBits, model.Statics.size(), report.Differences - before);
		report.Line(line);
	}

	if (models.size() != 2 || models[0].Queue != QueueInfantry || models[1].Queue != QueueVehicles)
	{
		report.Differ("models of queues 1 and 2", 2, static_cast<long long>(models.size()));
		std::fclose(pOut);
		return 1;
	}

	// Unit vectors.
	{
		const long long before = report.Differences;
		const uint32_t count = reader.U32();
		for (uint32_t i = 0; i < count && !reader.Bad; ++i)
		{
			const uint32_t operation = reader.U32();
			reader.Skip(4);
			const int64_t a = reader.I64();
			const int64_t b = reader.I64();
			const int64_t expected = reader.I64();
			bool known = false;
			const int64_t found = UnitValue(operation, a, b, known);
			if (!known || found != expected)
			{
				char what[128];
				std::snprintf(what, sizeof(what), "unit %u operation %u a %lld b %lld", i, operation, static_cast<long long>(a),
					static_cast<long long>(b));
				report.Differ(what, expected, found);
			}
		}

		std::snprintf(line, sizeof(line), "units %u differences %lld", count, report.Differences - before);
		report.Line(line);
	}

	// Model files changed byte by byte.
	{
		const long long before = report.Differences;
		const uint32_t count = reader.U32();
		std::array<int, 14> byReason {};
		for (uint32_t i = 0; i < count && !reader.Bad; ++i)
		{
			const uint8_t modelIndex = reader.U8();
			const uint8_t queue = reader.U8();
			const uint8_t flags = reader.U8();
			const uint8_t expected = reader.U8();
			const uint32_t length = reader.U32();
			const uint64_t fnv = reader.U64();
			const uint32_t patches = reader.U32();
			std::vector<uint8_t> bytes = models[modelIndex < 2 ? modelIndex : 0].File;
			for (uint32_t p = 0; p < patches; ++p)
			{
				const uint32_t offset = reader.U32();
				const uint32_t size = reader.U32();
				const uint8_t* pPatch = reader.Take(size);
				if (pPatch && offset <= bytes.size() && size <= bytes.size() - offset)
					std::memcpy(bytes.data() + offset, pPatch, size);
				else
					reader.Bad = true;
			}

			if (length != 0xFFFFFFFFu)
				bytes.resize(length, 0);

			static const uint8_t noBytes = 0;
			const uint8_t* pBytes = bytes.empty() ? &noBytes : bytes.data();
			uint8_t found = RefusalNone;
			if (flags & FlagCheckBytes)
			{
				found = CheckBytes((flags & FlagNullBytes) ? nullptr : pBytes, bytes.size(), fnv);
			}
			else
			{
				Model model;
				const bool noStamps = (flags & FlagNoStamps) != 0;
				found = model.Load(pBytes, bytes.size(), queue, noStamps ? nullptr : stamps, noStamps ? 0 : 1,
					signature ^ ((flags & FlagOtherSignature) ? 1u : 0u), (flags & FlagNoTable) ? emptyTable : table);
				report.Same("loaded after no refusal", found == RefusalNone ? 1 : 0, model.IsLoaded() ? 1 : 0);
			}

			if (static_cast<size_t>(found) < byReason.size())
				++byReason[found];

			char what[96];
			std::snprintf(what, sizeof(what), "refusal %u (model %u, queue %u, flags %u)", i, modelIndex, queue, flags);
			report.Same(what, expected, found);
		}

		std::snprintf(line, sizeof(line), "refusals %u by reason %d %d %d %d %d %d %d %d %d %d %d %d %d %d differences %lld", count,
			byReason[0], byReason[1], byReason[2], byReason[3], byReason[4], byReason[5], byReason[6], byReason[7], byReason[8],
			byReason[9], byReason[10], byReason[11], byReason[12], byReason[13], report.Differences - before);
		report.Line(line);
	}

	// The picks.
	const uint32_t pickCount = reader.U32();
	std::vector<PickGold> picks(pickCount < 1000000 ? pickCount : 0);
	for (auto& pick : picks)
	{
		ReadPick(reader, pick);
		if (reader.Bad)
			break;
	}

	const uint8_t* pEnd = reader.Take(4);
	if (reader.Bad || !pEnd || std::memcmp(pEnd, "END!", 4) != 0)
	{
		report.Differ("golden file end", 0, 1);
		std::fclose(pOut);
		return 1;
	}

	for (const auto& pick : picks)
	{
		if (pick.ModelQueue < 1 || pick.ModelQueue > 2)
		{
			report.Differ("model queue of a pick", 1, pick.ModelQueue);
			std::fclose(pOut);
			return 1;
		}

		for (const auto& candidate : pick.Candidates)
		{
			if (pick.Error == ErrorNone && (candidate.TypeIndex < 0
				|| static_cast<size_t>(candidate.TypeIndex) >= models[pick.ModelQueue - 1].Statics.size()))
			{
				report.Differ("type of a golden pick", 0, candidate.TypeIndex);
				std::fclose(pOut);
				return 1;
			}
		}
	}

	// First pass: a runner per model, every pick in order, with its trace.
	std::array<Runner, 2> runners;
	std::vector<Answer> answers(picks.size());
	{
		const long long before = report.Differences;
		for (size_t i = 0; i < picks.size(); ++i)
		{
			const PickGold& pick = picks[i];
			const ModelGold& model = models[pick.ModelQueue - 1];
			Trace trace;
			answers[i] = runners[pick.ModelQueue - 1].Run(model.Loaded, table, pick.View, &trace);
			ComparePick(report, pick, model, answers[i], trace);
			std::snprintf(line, sizeof(line), "pick %zu q%u k%u m%d p%u e%u i%d c%d t%016llx", i, pick.ModelQueue, pick.Kind,
				pick.Match == NotStored ? -1 : static_cast<int>(pick.Match), pick.Pick, answers[i].Error, answers[i].Index,
				answers[i].ConfidenceQ16, static_cast<unsigned long long>(TraceFnv(trace, answers[i])));
			report.Line(line);
		}

		std::snprintf(line, sizeof(line), "picks %zu differences %lld", picks.size(), report.Differences - before);
		report.Line(line);
	}

	// Determinism: the same runners again without traces, then new runners in reverse order.
	{
		long long warm = 0;
		long long reverse = 0;
		for (size_t i = 0; i < picks.size(); ++i)
		{
			const PickGold& pick = picks[i];
			const Answer answer = runners[pick.ModelQueue - 1].Run(models[pick.ModelQueue - 1].Loaded, table, pick.View);
			if (answer.Index != answers[i].Index || answer.ConfidenceQ16 != answers[i].ConfidenceQ16 || answer.Error != answers[i].Error)
				++warm;
		}

		std::array<Runner, 2> fresh;
		for (size_t i = picks.size(); i-- > 0;)
		{
			const PickGold& pick = picks[i];
			const Answer answer = fresh[pick.ModelQueue - 1].Run(models[pick.ModelQueue - 1].Loaded, table, pick.View);
			if (answer.Index != answers[i].Index || answer.ConfidenceQ16 != answers[i].ConfidenceQ16 || answer.Error != answers[i].Error)
				++reverse;
		}

		report.Same("determinism warm", 0, warm);
		report.Same("determinism reverse", 0, reverse);
		std::snprintf(line, sizeof(line), "determinism warm %lld reverse %lld", warm, reverse);
		report.Line(line);
	}

	// Agreement of the integer answer with the school's f32 answer on the stored picks.
	bool agreementHolds = true;
	for (uint8_t queue = 1; queue <= 2; ++queue)
	{
		long long count = 0;
		long long same = 0;
		long long close = 0;
		for (size_t i = 0; i < picks.size(); ++i)
		{
			const PickGold& pick = picks[i];
			if (pick.Kind != KindStored || pick.ModelQueue != queue || answers[i].Error != ErrorNone)
				continue;

			float school = 0.0f;
			std::memcpy(&school, &pick.SchoolConfidenceBits, sizeof(school));
			++count;
			same += answers[i].Index == pick.SchoolIndex ? 1 : 0;
			const double gap = static_cast<double>(answers[i].ConfidenceQ16) - static_cast<double>(school) * 65536.0;
			close += (gap <= 655.36 && gap >= -655.36) ? 1 : 0;
		}

		agreementHolds = agreementHolds && count > 0 && same * 100 >= count * 99 && close * 100 >= count * 99;
		std::snprintf(line, sizeof(line), "agreement q%u picks %lld same choice %lld confidence within 0.01 %lld", queue, count, same,
			close);
		report.Line(line);
	}

	report.Same("agreement of at least 99 %", 1, agreementHolds ? 1 : 0);

	// Timings, only on the console: the stored picks of each queue.
	for (uint8_t queue = 1; queue <= 2; ++queue)
	{
		std::vector<size_t> stored;
		for (size_t i = 0; i < picks.size(); ++i)
		{
			if (picks[i].Kind == KindStored && picks[i].ModelQueue == queue)
				stored.push_back(i);
		}

		if (stored.empty())
			continue;

		const ModelGold& model = models[queue - 1];
		long long checksum = 0;
		long long candidates = 0;
		for (const size_t i : stored)
			candidates += picks[i].View.Count;

		constexpr int rounds = 20;
		Runner warm;
		for (const size_t i : stored)
			checksum += warm.Run(model.Loaded, table, picks[i].View).Index;

		const auto warmStart = std::chrono::steady_clock::now();
		for (int round = 0; round < rounds; ++round)
		{
			for (const size_t i : stored)
				checksum += warm.Run(model.Loaded, table, picks[i].View).ConfidenceQ16;
		}

		const double warmTime = Microseconds(std::chrono::steady_clock::now() - warmStart);
		const auto coldStart = std::chrono::steady_clock::now();
		for (const size_t i : stored)
		{
			Runner cold;
			checksum += cold.Run(model.Loaded, table, picks[i].View).ConfidenceQ16;
		}

		const double coldTime = Microseconds(std::chrono::steady_clock::now() - coldStart);
		std::printf("time q%u: %zu picks, %.1f candidates on average; warm cache %.2f us per Run, empty cache %.2f us per Run (checksum %lld)\n",
			queue, stored.size(), static_cast<double>(candidates) / static_cast<double>(stored.size()),
			warmTime / (static_cast<double>(rounds) * static_cast<double>(stored.size())),
			coldTime / static_cast<double>(stored.size()), checksum);
	}

	long long errors = 0;
	for (const auto& pick : picks)
		errors += pick.Kind == KindError ? 1 : 0;

	std::snprintf(line, sizeof(line), "result picks %zu error picks %lld differences %lld", picks.size(), errors, report.Differences);
	report.Line(line);
	std::printf("%s\n", line);
	std::fclose(pOut);
	return report.Differences == 0 ? 0 : 1;
}
