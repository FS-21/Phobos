// NeuralAI.Step4Core.inl: The school's candidate network, answered with integers only (step 4, spec 26 §7).
// Part of NeuralAI.cpp, and of the standalone harness in Step4Harness, which includes nothing else of the game.
//
// It reads the school's model file (SHSCHOOL version 2: input set 2, spec 24 §18) and the shadow record's type table
// (TYPE, spec 21 §3) as they are, and answers one pick from the inputs of the school's WITHOUT encoding, the house's
// recent picks of the queue included (spec 24 §18.6). There is no floating point here: f32
// values are decoded from their bits, every sum is an int64 in a fixed order, and every rounding is the one of spec 26
// §7.5. The same inputs give the same bits on every PC and in every build. The trainer's step4_core.rs mirrors this
// file bit for bit: a change here goes there too, and the golden picks are made and checked again.
namespace Step4Core
{
	constexpr int SituationWidth = 274;
	constexpr int StaticWidth = 227;
	// The dynamic part: 8 values of the pick (spec 26 §7.4), then prev, prevwin and hist5 (spec 24 §18.1).
	constexpr int PickDynamicWidth = 8;
	constexpr int RecentWidth = 3;
	constexpr int DynamicWidth = PickDynamicWidth + RecentWidth;
	constexpr int CandidateWidth = StaticWidth + DynamicWidth;
	constexpr int MaxCandidates = 96;

	// The model file's version is its input set (spec 24 §18.3); this core reads input set 2 only.
	constexpr uint32_t ModelVersion = 2;
	// The recent picks of a house and queue (spec 24 §18.1): the last 5, and the frame windows of prevwin.
	constexpr int RecentPicks = 5;
	constexpr uint32_t RecentWindowFrames = 450;

	// The network of spec 24 §5.1 (the school's model.rs). Only the two situation layers, the candidate layer and the
	// two choice layers are used; the rule head is in the file and is never read.
	constexpr int InputCount = 256;
	constexpr int AdviceFirst = 208;
	constexpr int AdviceLast = 229;
	constexpr int SituationHidden = 128;
	constexpr int SituationOut = 64;
	constexpr int CandidateOut = 64;
	constexpr int ChoiceHidden = 64;
	constexpr int ChoiceIn = SituationOut + 2 * CandidateOut;
	constexpr int RuleHidden = 64;
	constexpr int RuleCodes = 26;
	constexpr int FactoryColumns = 7;
	constexpr size_t MaxModelSize = 4 * 1024 * 1024;

	// Q16 and the limits of spec 26 §7.5.
	constexpr int64_t One = 65536;
	constexpr int64_t ValueLimit = int64_t(1) << 61;
	constexpr int64_t DifferenceLimit = int64_t(1) << 39;
	constexpr int64_t WeightLimit = int64_t(1) << 22;
	constexpr int64_t BiasLimit = int64_t(1) << 31;
	constexpr int64_t Ln2Q30 = 744261118;
	constexpr int64_t Log2eQ30 = 1549082005;
	constexpr int64_t CostLimit = 5 * One;
	// Above this, damage × burst × 100 × 65536 does not fit in an int64.
	constexpr int64_t RateProductLimit = INT64_MAX / (100 * One);

	// Kinds of the type table, and the queues that step 4 answers (its version 1: infantry and vehicles).
	constexpr int KindBuilding = 0;
	constexpr int KindInfantry = 1;
	constexpr int KindUnit = 2;
	constexpr int Kinds = 4;
	constexpr uint8_t QueueInfantry = 1;
	constexpr uint8_t QueueVehicles = 2;

	// Candidate flags that the WITHOUT encoding reads (spec 21 §4).
	constexpr uint8_t CandidateInProduction = 2;
	constexpr uint8_t CandidateYardBuilds = 4;
	constexpr uint8_t CandidateDeployerOnly = 8;
	constexpr uint16_t OwnedUnknown = 65535;

	// Type flags that the candidate encoding reads (spec 21 §3).
	constexpr int TypeFlagCount = 29;
	constexpr int FlagHarvester = 12;
	constexpr int FlagRefinery = 19;
	constexpr int FlagConstructionYard = 23;
	constexpr int FlagIsBaseDefense = 24;

	// Refusal reasons of a model file (spec 26 §5.3). The caller gives 1 (no path) itself.
	enum Refusal : uint8_t
	{
		RefusalNone = 0,
		RefusalNoPath = 1,
		RefusalUnreadable = 2,
		RefusalFileHash = 3,
		RefusalMagic = 4,
		RefusalStamp = 5,
		RefusalRulesSignature = 6,
		RefusalIndexSpace = 7,
		RefusalFeatureHash = 8,
		RefusalShape = 9,
		RefusalWeights = 10,
		RefusalCalibration = 11,
		RefusalQueue = 12,
		RefusalCut = 13
	};

	// Errors of an answer (spec 26 §7.7). Any of them stops step 4 for the rest of the match.
	enum Error : uint8_t
	{
		ErrorNone = 0,
		ErrorTypeOutOfTable = 1,
		ErrorWrongKind = 2,
		ErrorSaturation = 3,
		ErrorCandidates = 4
	};

	// P[k] = round(2^30 × 2^(-k / 256)), k = 0 to 256. The literals are the contract; the trainer regenerates them and
	// checks each one within 1.
	constexpr int32_t PowerTable[257] =
	{
		1073741824, 1070838486, 1067942999, 1065055341, 1062175491, 1059303428, 1056439131, 1053582579,
		1050733751, 1047892626, 1045059183, 1042233401, 1039415261, 1036604740, 1033801819, 1031006477,
		1028218693, 1025438448, 1022665720, 1019900489, 1017142735, 1014392438, 1011649578, 1008914134,
		1006186087, 1003465416, 1000752102, 998046124, 995347464, 992656100, 989972014, 987295185,
		984625594, 981963222, 979308048, 976660054, 974019220, 971385527, 968758955, 966139485,
		963527098, 960921775, 958323496, 955732243, 953147997, 950570738, 948000448, 945437108,
		942880699, 940331203, 937788600, 935252872, 932724001, 930201967, 927686753, 925178340,
		922676710, 920181844, 917693724, 915212331, 912737649, 910269657, 907808339, 905353676,
		902905651, 900464244, 898029440, 895601218, 893179563, 890764456, 888355878, 885953814,
		883558244, 881169153, 878786521, 876410331, 874040567, 871677210, 869320244, 866969651,
		864625413, 862287515, 859955938, 857630665, 855311680, 852998965, 850692504, 848392279,
		846098274, 843810471, 841528855, 839253408, 836984114, 834720956, 832463917, 830212982,
		827968132, 825729353, 823496627, 821269938, 819049271, 816834607, 814625932, 812423229,
		810226483, 808035676, 805850792, 803671817, 801498734, 799331526, 797170178, 795014675,
		792865000, 790721137, 788583072, 786450787, 784324269, 782203500, 780088465, 777979150,
		775875538, 773777614, 771685363, 769598769, 767517817, 765442492, 763372778, 761308661,
		759250125, 757197155, 755149737, 753107854, 751071493, 749040637, 747015274, 744995386,
		742980960, 740971982, 738968435, 736970306, 734977579, 732990241, 731008277, 729031671,
		727060411, 725094480, 723133865, 721178552, 719228525, 717283772, 715344277, 713410026,
		711481005, 709557200, 707638598, 705725183, 703816941, 701913860, 700015924, 698123120,
		696235434, 694352853, 692475362, 690602947, 688735596, 686873293, 685016026, 683163781,
		681316545, 679474303, 677637043, 675804750, 673977412, 672155015, 670337545, 668524990,
		666717336, 664914570, 663116678, 661323648, 659535466, 657752119, 655973594, 654199878,
		652430958, 650666822, 648907455, 647152846, 645402981, 643657847, 641917433, 640181724,
		638450708, 636724373, 635002706, 633285695, 631573326, 629865587, 628162466, 626463950,
		624770026, 623080683, 621395908, 619715688, 618040012, 616368866, 614702239, 613040119,
		611382493, 609729349, 608080675, 606436459, 604796689, 603161352, 601530438, 599903933,
		598281827, 596664106, 595050760, 593441776, 591837143, 590236848, 588640881, 587049229,
		585461881, 583878825, 582300049, 580725543, 579155293, 577589290, 576027521, 574469975,
		572916640, 571367506, 569822560, 568281792, 566745190, 565212742, 563684439, 562160268,
		560640218, 559124278, 557612438, 556104685, 554601009, 553101399, 551605844, 550114332,
		548626854, 547143398, 545663953, 544188508, 542717053, 541249576, 539786068, 538326517,
		536870912
	};

	// L[i] = round(2^30 × log2(1 + i / 256)), i = 0 to 256.
	constexpr int32_t LogTable[257] =
	{
		0, 6039314, 12055174, 18047761, 24017256, 29963836, 35887675, 41788947,
		47667823, 53524472, 59359063, 65171760, 70962728, 76732128, 82480119, 88206862,
		93912511, 99597222, 105261148, 110904440, 116527248, 122129721, 127712004, 133274244,
		138816582, 144339162, 149842124, 155325606, 160789745, 166234679, 171660541, 177067464,
		182455581, 187825021, 193175914, 198508388, 203822568, 209118580, 214396548, 219656594,
		224898839, 230123404, 235330407, 240519966, 245692198, 250847218, 255985140, 261106077,
		266210141, 271297442, 276368092, 281422197, 286459867, 291481207, 296486323, 301475319,
		306448299, 311405366, 316346620, 321272163, 326182095, 331076513, 335955515, 340819199,
		345667660, 350500993, 355319292, 360122651, 364911162, 369684916, 374444004, 379188517,
		383918542, 388634168, 393335482, 398022572, 402695523, 407354420, 411999347, 416630388,
		421247625, 425851141, 430441017, 435017334, 439580170, 444129607, 448665721, 453188592,
		457698295, 462194908, 466678506, 471149164, 475606957, 480051959, 484484242, 488903880,
		493310944, 497705506, 502087636, 506457405, 510814882, 515160136, 519493235, 523814248,
		528123241, 532420281, 536705435, 540978767, 545240343, 549490228, 553728485, 557955178,
		562170370, 566374123, 570566499, 574747559, 578917365, 583075977, 587223455, 591359858,
		595485245, 599599675, 603703206, 607795895, 611877800, 615948977, 620009483, 624059373,
		628098702, 632127527, 636145900, 640153876, 644151509, 648138853, 652115959, 656082880,
		660039669, 663986377, 667923055, 671849754, 675766525, 679673418, 683570481, 687457766,
		691335320, 695203192, 699061430, 702910083, 706749198, 710578822, 714399001, 718209783,
		722011213, 725803337, 729586201, 733359850, 737124328, 740879680, 744625951, 748363183,
		752091421, 755810707, 759521085, 763222597, 766915285, 770599192, 774274358, 777940826,
		781598637, 785247830, 788888448, 792520529, 796144114, 799759243, 803365955, 806964289,
		810554283, 814135978, 817709409, 821274617, 824831638, 828380510, 831921271, 835453956,
		838978604, 842495250, 846003931, 849504683, 852997541, 856482542, 859959719, 863429109,
		866890747, 870344666, 873790901, 877229486, 880660455, 884083842, 887499680, 890908003,
		894308843, 897702233, 901088206, 904466794, 907838029, 911201944, 914558569, 917907937,
		921250079, 924585025, 927912807, 931233456, 934547002, 937853475, 941152905, 944445323,
		947730758, 951009239, 954280797, 957545460, 960803257, 964054218, 967298370, 970535742,
		973766362, 976990259, 980207461, 983417995, 986621888, 989819169, 993009864, 996194001,
		999371606, 1002542707, 1005707329, 1008865499, 1012017244, 1015162589, 1018301561, 1021434185,
		1024560487, 1027680492, 1030794226, 1033901713, 1037002979, 1040098049, 1043186948, 1046269699,
		1049346328, 1052416858, 1055481314, 1058539720, 1061592099, 1064638476, 1067678873, 1070713315,
		1073741824
	};

	// The WITHOUT feature names of the school (features.rs: situation_names, then candidate_names, variant 0), in the
	// order of the columns. The seven nullptr entries are the Factory columns, named from the model file's values.
	// Any change to the inputs, the candidate notes, the condition bits or the type table must remove stamps from the
	// accepted list of the caller (Step4DataStamps, spec 26 §7.2): the hash catches a changed list, not a changed
	// meaning.
	constexpr int FeatureCount = SituationWidth + CandidateWidth;
	constexpr int FactoryNameAt = SituationWidth + 90;
	constexpr const char* FeatureNames[FeatureCount] =
	{
		"in0", "in1", "in2", "in3", "in4", "in5", "in6", "in7", "in8", "in9", "in10", "in11", "in12", "in13", "in14",
		"in15", "in16", "in17", "in18", "in19", "in20", "in21", "in22", "in23", "in24", "in25", "in26", "in27", "in28",
		"in29", "in30", "in31", "in32", "in33", "in34", "in35", "in36", "in37", "in38", "in39", "in40", "in41", "in42",
		"in43", "in44", "in45", "in46", "in47", "in48", "in49", "in50", "in51", "in52", "in53", "in54", "in55", "in56",
		"in57", "in58", "in59", "in60", "in61", "in62", "in63", "in64", "in65", "in66", "in67", "in68", "in69", "in70",
		"in71", "in72", "in73", "in74", "in75", "in76", "in77", "in78", "in79", "in80", "in81", "in82", "in83", "in84",
		"in85", "in86", "in87", "in88", "in89", "in90", "in91", "in92", "in93", "in94", "in95", "in96", "in97", "in98",
		"in99", "in100", "in101", "in102", "in103", "in104", "in105", "in106", "in107", "in108", "in109", "in110", "in111",
		"in112", "in113", "in114", "in115", "in116", "in117", "in118", "in119", "in120", "in121", "in122", "in123",
		"in124", "in125", "in126", "in127", "in128", "in129", "in130", "in131", "in132", "in133", "in134", "in135",
		"in136", "in137", "in138", "in139", "in140", "in141", "in142", "in143", "in144", "in145", "in146", "in147",
		"in148", "in149", "in150", "in151", "in152", "in153", "in154", "in155", "in156", "in157", "in158", "in159",
		"in160", "in161", "in162", "in163", "in164", "in165", "in166", "in167", "in168", "in169", "in170", "in171",
		"in172", "in173", "in174", "in175", "in176", "in177", "in178", "in179", "in180", "in181", "in182", "in183",
		"in184", "in185", "in186", "in187", "in188", "in189", "in190", "in191", "in192", "in193", "in194", "in195",
		"in196", "in197", "in198", "in199", "in200", "in201", "in202", "in203", "in204", "in205", "in206", "in207",
		"in230", "in231", "in232", "in233", "in234", "in235", "in236", "in237", "in238", "in239", "in240", "in241",
		"in242", "in243", "in244", "in245", "in246", "in247", "in248", "in249", "in250", "in251", "in252", "in253",
		"in254", "in255", "money_log", "money_negative", "condition0", "condition1", "condition2", "condition3",
		"condition4", "condition5", "condition6", "condition7", "condition8", "condition9", "condition10",
		"difficulty_hard", "difficulty_normal", "difficulty_easy", "archetype0", "archetype1", "archetype2", "archetype3",
		"archetype4", "archetype5", "archetype6", "archetype7", "archetype8", "archetype9", "archetype_other", "expert0",
		"expert1", "expert2", "expert3", "expert4", "expert5", "expert6", "expert7", "expert8", "expert9", "policy0",
		"policy1", "frame_log", "cost_log", "strength_log", "tech_level_log", "speed_log", "sight_log",
		"sensors_sight_log", "passengers_log", "size_log", "size_limit_log", "storage_log", "weapon_count_log",
		"power_bonus_log", "power_drain_log", "number_of_docks_log", "produce_cash_amount_log", "has_superweapon",
		"flag_Naval", "flag_ResourceGatherer", "flag_ResourceDestination", "flag_Crusher", "flag_OmniCrusher",
		"flag_Sensors", "flag_Cloakable", "flag_Underwater", "flag_ConsideredAircraft", "flag_Organic", "flag_OpenTopped",
		"flag_DeployFire", "flag_Harvester", "flag_Engineer", "flag_Infiltrate", "flag_Assaulter", "flag_Occupier",
		"flag_C4", "flag_Powered", "flag_Refinery", "flag_Radar", "flag_Helipad", "flag_UnitRepair",
		"flag_ConstructionYard", "flag_IsBaseDefense", "flag_Capturable", "flag_CanBeOccupied", "flag_IsAIOnlyBuilding",
		"flag_IsKeptFromAI", "armor0", "armor1", "armor2", "armor3", "armor4", "armor5", "armor6", "armor7", "armor8",
		"armor9", "armor10", "armor_11_or_more", "movement_zone0", "movement_zone1", "movement_zone2", "movement_zone3",
		"movement_zone4", "movement_zone5", "movement_zone6", "movement_zone7", "movement_zone8", "movement_zone9",
		"movement_zone10", "movement_zone11", "movement_zone12", "movement_zone13", "movement_zone_other",
		"speed_type_none", "speed_type0", "speed_type1", "speed_type2", "speed_type3", "speed_type4", "speed_type5",
		"speed_type6", "speed_type7", "speed_type_other", "build_cat_none", "build_cat0", "build_cat1", "build_cat2",
		"build_cat3", "build_cat4", "build_cat5", "build_cat_other", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
		nullptr, "factory_other", "weapon1_present", "weapon1_damage", "weapon1_ambient_damage", "weapon1_burst",
		"weapon1_rof", "weapon1_range", "weapon1_minimum_range", "weapon1_speed", "weapon1_rot", "weapon1_projectile_aa",
		"weapon1_projectile_ag", "weapon1_projectile_inviso", "weapon1_verses0", "weapon1_verses1", "weapon1_verses2",
		"weapon1_verses3", "weapon1_verses4", "weapon1_verses5", "weapon1_verses6", "weapon1_verses7", "weapon1_verses8",
		"weapon1_verses9", "weapon1_verses10", "weapon1_cell_spread", "weapon1_percent_at_max", "weapon1_warhead_wall",
		"weapon1_warhead_affects_allies", "weapon1_warhead_em_effect", "weapon1_warhead_mind_control",
		"weapon1_damage_rate", "weapon2_present", "weapon2_damage", "weapon2_ambient_damage", "weapon2_burst",
		"weapon2_rof", "weapon2_range", "weapon2_minimum_range", "weapon2_speed", "weapon2_rot", "weapon2_projectile_aa",
		"weapon2_projectile_ag", "weapon2_projectile_inviso", "weapon2_verses0", "weapon2_verses1", "weapon2_verses2",
		"weapon2_verses3", "weapon2_verses4", "weapon2_verses5", "weapon2_verses6", "weapon2_verses7", "weapon2_verses8",
		"weapon2_verses9", "weapon2_verses10", "weapon2_cell_spread", "weapon2_percent_at_max", "weapon2_warhead_wall",
		"weapon2_warhead_affects_allies", "weapon2_warhead_em_effect", "weapon2_warhead_mind_control",
		"weapon2_damage_rate", "elite_weapon1_present", "elite_weapon1_damage", "elite_weapon1_ambient_damage",
		"elite_weapon1_burst", "elite_weapon1_rof", "elite_weapon1_range", "elite_weapon1_minimum_range",
		"elite_weapon1_speed", "elite_weapon1_rot", "elite_weapon1_projectile_aa", "elite_weapon1_projectile_ag",
		"elite_weapon1_projectile_inviso", "elite_weapon1_verses0", "elite_weapon1_verses1", "elite_weapon1_verses2",
		"elite_weapon1_verses3", "elite_weapon1_verses4", "elite_weapon1_verses5", "elite_weapon1_verses6",
		"elite_weapon1_verses7", "elite_weapon1_verses8", "elite_weapon1_verses9", "elite_weapon1_verses10",
		"elite_weapon1_cell_spread", "elite_weapon1_percent_at_max", "elite_weapon1_warhead_wall",
		"elite_weapon1_warhead_affects_allies", "elite_weapon1_warhead_em_effect", "elite_weapon1_warhead_mind_control",
		"elite_weapon1_damage_rate", "elite_weapon2_present", "elite_weapon2_damage", "elite_weapon2_ambient_damage",
		"elite_weapon2_burst", "elite_weapon2_rof", "elite_weapon2_range", "elite_weapon2_minimum_range",
		"elite_weapon2_speed", "elite_weapon2_rot", "elite_weapon2_projectile_aa", "elite_weapon2_projectile_ag",
		"elite_weapon2_projectile_inviso", "elite_weapon2_verses0", "elite_weapon2_verses1", "elite_weapon2_verses2",
		"elite_weapon2_verses3", "elite_weapon2_verses4", "elite_weapon2_verses5", "elite_weapon2_verses6",
		"elite_weapon2_verses7", "elite_weapon2_verses8", "elite_weapon2_verses9", "elite_weapon2_verses10",
		"elite_weapon2_cell_spread", "elite_weapon2_percent_at_max", "elite_weapon2_warhead_wall",
		"elite_weapon2_warhead_affects_allies", "elite_weapon2_warhead_em_effect", "elite_weapon2_warhead_mind_control",
		"elite_weapon2_damage_rate", "deploys_into", "deploys_into_construction_yard", "deploys_into_refinery",
		"deploys_into_base_defense", "deploys_into_more_power", "deploys_into_factory", "undeploys_into", "free_unit",
		"free_unit_harvester", "owned_log", "owned_not_known", "in_production", "yard_builds", "deployer_only",
		"cost_against_money", "cost_rank", "candidates_log", "prev", "prevwin", "hist5"
	};

	// A missing name would be a null entry, read as a Factory column: only the seven Factory entries are null.
	constexpr int NullFeatureNames()
	{
		int count = 0;
		for (const char* pName : FeatureNames)
			count += pName == nullptr ? 1 : 0;

		return count;
	}

	static_assert(NullFeatureNames() == FactoryColumns && FeatureNames[FactoryNameAt] == nullptr
		&& FeatureNames[FactoryNameAt + FactoryColumns - 1] == nullptr && FeatureNames[FeatureCount - 1] != nullptr);

	// Hashes and the draw (spec 26 §4).

	inline uint64_t Fnv1a64(const void* data, size_t size, uint64_t hash = 0xcbf29ce484222325ull)
	{
		const uint8_t* pBytes = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < size; ++i)
		{
			hash ^= pBytes[i];
			hash *= 0x100000001b3ull;
		}

		return hash;
	}

	// The splitmix64 finalizer.
	inline uint64_t Mix64(uint64_t value)
	{
		value ^= value >> 30;
		value *= 0xbf58476d1ce4e5b9ull;
		value ^= value >> 27;
		value *= 0x94d049bb133111ebull;
		value ^= value >> 31;
		return value;
	}

	// The top 16 bits of mix(FNV-1a-64("PHSTEP4\0" seed house queue window)), integers little-endian.
	inline uint16_t DrawValue(uint32_t seed, uint8_t house, uint8_t queue, uint32_t window)
	{
		uint8_t bytes[18] = { 'P', 'H', 'S', 'T', 'E', 'P', '4', 0 };
		for (int i = 0; i < 4; ++i)
		{
			bytes[8 + i] = static_cast<uint8_t>(seed >> (8 * i));
			bytes[14 + i] = static_cast<uint8_t>(window >> (8 * i));
		}

		bytes[12] = house;
		bytes[13] = queue;
		return static_cast<uint16_t>(Mix64(Fnv1a64(bytes, sizeof(bytes))) >> 48);
	}

	// A window goes to the network if its value is below floor(share × 65536 / 100).
	inline bool GoesToNetwork(uint16_t value, int sharePercent)
	{
		const int share = sharePercent < 0 ? 0 : (sharePercent > 100 ? 100 : sharePercent);
		const uint32_t limit = static_cast<uint32_t>(share) * 65536u / 100u;
		return value < limit;
	}

	// min(confidence / 6554, 9), the telemetry bucket of an answer.
	inline int ConfidenceBucket(int32_t confidenceQ16)
	{
		if (confidenceQ16 <= 0)
			return 0;

		const int bucket = confidenceQ16 / 6554;
		return bucket < 9 ? bucket : 9;
	}

	// The pass is sure when the confidence reaches τ. A τ of 1 or more never answers (spec 26 §7.5).
	inline bool IsSure(int32_t confidenceQ16, int32_t tauQ16)
	{
		return tauQ16 < One && confidenceQ16 >= tauQ16;
	}

	// Little-endian reads.

	inline uint16_t ReadU16(const uint8_t* p)
	{
		return static_cast<uint16_t>(p[0] | (p[1] << 8));
	}

	inline uint32_t ReadU32(const uint8_t* p)
	{
		return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16)
			| (static_cast<uint32_t>(p[3]) << 24);
	}

	inline uint64_t ReadU64(const uint8_t* p)
	{
		return static_cast<uint64_t>(ReadU32(p)) | (static_cast<uint64_t>(ReadU32(p + 4)) << 32);
	}

	inline int16_t ReadI16(const uint8_t* p)
	{
		return static_cast<int16_t>(ReadU16(p));
	}

	inline int32_t ReadI32(const uint8_t* p)
	{
		return static_cast<int32_t>(ReadU32(p));
	}

	// Arithmetic (spec 26 §7.5).

	// value / 2^shift rounded half up with an arithmetic shift, that is (value + 2^(shift - 1)) >> shift. It is
	// computed as ((value >> (shift - 1)) + 1) >> 1, which gives the same value and cannot overflow. Shifts past 63
	// give 0. A shift of 0 or less returns the value.
	inline int64_t RoundShift(int64_t value, int shift)
	{
		if (shift <= 0)
			return value;

		const int first = shift - 1 > 63 ? 63 : shift - 1;
		return ((value >> first) + 1) >> 1;
	}

	inline int32_t SaturateInt32(int64_t value)
	{
		if (value > INT32_MAX)
			return INT32_MAX;

		if (value < INT32_MIN)
			return INT32_MIN;

		return static_cast<int32_t>(value);
	}

	inline int64_t Clamp64(int64_t value, int64_t limit)
	{
		return value > limit ? limit : (value < -limit ? -limit : value);
	}

	// numerator / denominator rounded half away from zero (rdiv); the denominator is above 0.
	inline int64_t RoundDivide(int64_t numerator, int64_t denominator)
	{
		int64_t quotient = numerator / denominator;
		const int64_t remainder = numerator % denominator;
		const int64_t twice = (remainder < 0 ? -remainder : remainder) * 2;
		if (twice >= denominator)
			quotient += numerator < 0 ? -1 : 1;

		return quotient;
	}

	inline bool IsFiniteFloat(uint32_t bits)
	{
		return ((bits >> 23) & 0xFF) != 0xFF;
	}

	// An f32 from its bits, in Q16. Exponent field e and mantissa field m give ±(2^23 + m) × 2^(e - 150), and e = 0
	// gives 0. The value is (signed mantissa) × 2^(e - 134): a left shift, or a right shift rounded half up. It
	// saturates at ±2^61. The caller refuses e = 255 before.
	inline int64_t FloatToQ16(uint32_t bits)
	{
		const int exponent = static_cast<int>((bits >> 23) & 0xFF);
		if (exponent == 0)
			return 0;

		const int64_t mantissa = static_cast<int64_t>((bits & 0x7FFFFF) | 0x800000);
		const bool negative = (bits >> 31) != 0;
		const int shift = exponent - 150 + 16;
		if (shift > 37)
			return negative ? -ValueLimit : ValueLimit;

		if (shift >= 0)
		{
			const int64_t value = mantissa * (int64_t(1) << shift);
			return negative ? -value : value;
		}

		return RoundShift(negative ? -mantissa : mantissa, -shift);
	}

	// Division by an f32 M × 2^k, M = 2^23 + m (spec 26 §7.5). R = floor(2^46 / M) is computed once. The quotient of d
	// is round_shift(d × R, 46 + k) with d clamped to ±2^39, saturated to int32. A divisor below 2^-22 (46 + k <= 0)
	// gives sign(d) × (2^31 - 1). A divisor of 0, a negative one or one without a normal exponent gives 0, as a
	// deviation of 0 does in the school.
	constexpr uint8_t DivisorZero = 0;
	constexpr uint8_t DivisorNormal = 1;
	constexpr uint8_t DivisorTiny = 2;

	struct Divisor
	{
		uint8_t Mode = DivisorZero;
		int32_t Shift = 0;
		int64_t Reciprocal = 0;
	};

	inline Divisor MakeDivisor(uint32_t bits)
	{
		Divisor divisor;
		const int exponent = static_cast<int>((bits >> 23) & 0xFF);
		if ((bits >> 31) != 0 || exponent == 0 || exponent == 0xFF)
			return divisor;

		const int shift = 46 + exponent - 150;
		if (shift <= 0)
		{
			divisor.Mode = DivisorTiny;
			return divisor;
		}

		const int64_t mantissa = static_cast<int64_t>((bits & 0x7FFFFF) | 0x800000);
		divisor.Mode = DivisorNormal;
		divisor.Shift = shift;
		divisor.Reciprocal = (int64_t(1) << 46) / mantissa;
		return divisor;
	}

	inline int32_t Divide(int64_t value, const Divisor& divisor)
	{
		if (divisor.Mode == DivisorZero)
			return 0;

		const int64_t difference = Clamp64(value, DifferenceLimit);
		if (divisor.Mode == DivisorTiny)
			return difference > 0 ? INT32_MAX : (difference < 0 ? -INT32_MAX : 0);

		return SaturateInt32(RoundShift(difference * divisor.Reciprocal, divisor.Shift));
	}

	// ln(n) in Q16 for 1 <= n < 2^62: log2 from the normalized mantissa q in [2^30, 2^31) and the table L, interpolated
	// over the 8 bits after the index, then times ln 2. n below 1 gives 0.
	inline int64_t Ln16(int64_t value)
	{
		if (value < 1)
			return 0;

		int whole = 0;
		while (whole < 62 && (value >> (whole + 1)) != 0)
			++whole;

		const int64_t mantissa = whole <= 30 ? value * (int64_t(1) << (30 - whole)) : value >> (whole - 30);
		const int64_t below = mantissa - (int64_t(1) << 30);
		const int index = static_cast<int>(below >> 22);
		const int64_t fraction = (below >> 14) & 0xFF;
		const int64_t low = LogTable[index];
		const int64_t log2Fraction = low + RoundShift((LogTable[index + 1] - low) * fraction, 8);
		const int64_t log2Q16 = RoundShift(static_cast<int64_t>(whole) * (int64_t(1) << 30) + log2Fraction, 14);
		return RoundShift(log2Q16 * Ln2Q30, 30);
	}

	// 2^(-w / 65536) in Q30 for w >= 0: the integer part n = w >> 16 gives 0 from 31 on; the fraction is read in P,
	// interpolated over its low 8 bits, then shifted right by n.
	inline int64_t Exp2NegQ30(int64_t w)
	{
		if (w < 0)
			w = 0;

		const int64_t whole = w >> 16;
		if (whole >= 31)
			return 0;

		const int fraction = static_cast<int>(w & 0xFFFF);
		const int index = fraction >> 8;
		const int64_t low = fraction & 0xFF;
		const int64_t high = PowerTable[index];
		const int64_t value = high + RoundShift((PowerTable[index + 1] - high) * low, 8);
		return RoundShift(value, static_cast<int>(whole));
	}

	// sign(v) × ln16(|v| + 1).
	inline int64_t SignedLog(int64_t value)
	{
		const int64_t log = Ln16((value < 0 ? -value : value) + 1);
		return value < 0 ? -log : log;
	}

	// The type table (spec 21 §3), read field by field. The checks are those of the school's types.rs parse, so a
	// table that the school refuses is refused here too, and every index that the encoding follows is in range.

	constexpr int TableHeaderSize = 36;
	constexpr int TypeSize = 128;
	constexpr int WeaponSize = 64;
	constexpr int WarheadSize = 80;
	constexpr int IdSize = 24;
	constexpr int Armors = 11;
	constexpr int WarheadNumbers = Armors + 2;

	enum TypeValue : int
	{
		ValueCost,
		ValueStrength,
		ValueTechLevel,
		ValueSpeed,
		ValueSight,
		ValueArmor,
		ValueSensorsSight,
		ValueMovementZone,
		ValueSpeedType,
		ValuePassengers,
		ValueSize,
		ValueSizeLimit,
		ValueStorage,
		ValueWeaponCount,
		ValueBuildCat,
		ValueFactory,
		ValuePowerBonus,
		ValuePowerDrain,
		ValueNumberOfDocks,
		ValueProduceCashAmount,
		ValueSuperWeapon,
		TypeValueCount
	};

	struct TypeRecord
	{
		int32_t Values[TypeValueCount];
		uint32_t Flags;
		int16_t Weapons[4];
		int16_t DeploysInto;
		int16_t UndeploysInto;
		int16_t FreeUnit;

		bool Has(int bit) const
		{
			return (this->Flags >> bit) & 1;
		}
	};

	struct WeaponRecord
	{
		// Damage, AmbientDamage, Burst, ROF, Range, MinimumRange, Speed, ROT.
		int32_t Values[8];
		uint32_t ProjectileFlags;
		int16_t Warhead;
	};

	struct WarheadRecord
	{
		// Bits of the f32 Verses against the 11 armors, CellSpread and PercentAtMax.
		uint32_t Numbers[WarheadNumbers];
		uint32_t Flags;
	};

	class TypeTable
	{
	public:
		// Reads a TYPE payload. On a refusal the table is empty, and every lookup fails.
		bool Parse(const uint8_t* payload, size_t size)
		{
			this->Clear();
			++this->Generation;
			if (!payload || size < static_cast<size_t>(TableHeaderSize))
				return false;

			if (ReadU16(payload) != 1 || ReadU16(payload + 2) != 0)
				return false;

			uint64_t typeCount = 0;
			int counts[Kinds] {};
			for (int kind = 0; kind < Kinds; ++kind)
			{
				const uint32_t count = ReadU32(payload + 4 + 4 * kind);
				if (count < 1 || count > 32767)
					return false;

				counts[kind] = static_cast<int>(count);
				typeCount += count;
			}

			if (ReadU16(payload + 20) != TypeSize || ReadU16(payload + 22) != WeaponSize || ReadU16(payload + 24) != WarheadSize
				|| ReadU16(payload + 26) != 0)
			{
				return false;
			}

			const uint64_t weaponCount = ReadU32(payload + 28);
			const uint64_t warheadCount = ReadU32(payload + 32);
			const uint64_t expected = TableHeaderSize + typeCount * TypeSize + weaponCount * WeaponSize + warheadCount * WarheadSize;
			if (expected != static_cast<uint64_t>(size))
				return false;

			const uint8_t* pAt = payload + TableHeaderSize;
			std::vector<TypeRecord> types(static_cast<size_t>(typeCount));
			size_t record = 0;
			for (int kind = 0; kind < Kinds; ++kind)
			{
				for (int index = 0; index < counts[kind]; ++index, ++record, pAt += TypeSize)
				{
					if (!IsGoodId(pAt))
						return false;

					TypeRecord& type = types[record];
					for (int value = 0; value < TypeValueCount; ++value)
						type.Values[value] = ReadI32(pAt + IdSize + 4 * value);

					type.Flags = ReadU32(pAt + IdSize + 84);
					for (int weapon = 0; weapon < 4; ++weapon)
						type.Weapons[weapon] = ReadI16(pAt + 112 + 2 * weapon);

					type.DeploysInto = ReadI16(pAt + 120);
					type.UndeploysInto = ReadI16(pAt + 122);
					type.FreeUnit = ReadI16(pAt + 124);
					if (ReadU16(pAt + 126) != 0 || !IsGoodType(type, kind, weaponCount, counts[KindBuilding], counts[KindUnit]))
						return false;
				}
			}

			std::vector<WeaponRecord> weapons(static_cast<size_t>(weaponCount));
			for (auto& weapon : weapons)
			{
				if (!IsGoodId(pAt))
					return false;

				for (int value = 0; value < 8; ++value)
					weapon.Values[value] = ReadI32(pAt + IdSize + 4 * value);

				weapon.ProjectileFlags = ReadU32(pAt + 56);
				weapon.Warhead = ReadI16(pAt + 60);
				if (ReadU16(pAt + 62) != 0 || (weapon.ProjectileFlags & ~7u) != 0 || !IsGoodIndex(weapon.Warhead, warheadCount))
					return false;

				pAt += WeaponSize;
			}

			std::vector<WarheadRecord> warheads(static_cast<size_t>(warheadCount));
			for (auto& warhead : warheads)
			{
				if (!IsGoodId(pAt))
					return false;

				for (int number = 0; number < WarheadNumbers; ++number)
				{
					warhead.Numbers[number] = ReadU32(pAt + IdSize + 4 * number);
					if (!IsFiniteFloat(warhead.Numbers[number]))
						return false;
				}

				warhead.Flags = ReadU32(pAt + 76);
				if ((warhead.Flags & ~15u) != 0)
					return false;

				pAt += WarheadSize;
			}

			// The trait key of every type (the school's types.rs trait_keys, spec 24 §18.6): FNV-1a 64 of the type record
			// with its ID as zeros, then for each of its weapon slots in order that holds a weapon, that weapon's record
			// with its ID as zeros and, if the weapon has a warhead, the warhead's record with its ID as zeros. A type
			// renamed, or another type with the same traits, has the same key.
			const uint8_t zeroId[IdSize] {};
			const uint8_t* pTypeRecords = payload + TableHeaderSize;
			const uint8_t* pWeaponRecords = pTypeRecords + static_cast<size_t>(typeCount) * TypeSize;
			const uint8_t* pWarheadRecords = pWeaponRecords + static_cast<size_t>(weaponCount) * WeaponSize;
			std::vector<uint64_t> keys(static_cast<size_t>(typeCount));
			for (size_t index = 0; index < keys.size(); ++index)
			{
				const uint8_t* pType = pTypeRecords + index * TypeSize;
				uint64_t key = Fnv1a64(zeroId, IdSize);
				key = Fnv1a64(pType + IdSize, TypeSize - IdSize, key);
				for (const int16_t weapon : types[index].Weapons)
				{
					if (weapon < 0)
						continue;

					const uint8_t* pWeapon = pWeaponRecords + static_cast<size_t>(weapon) * WeaponSize;
					key = Fnv1a64(zeroId, IdSize, key);
					key = Fnv1a64(pWeapon + IdSize, WeaponSize - IdSize, key);
					const int16_t warhead = weapons[static_cast<size_t>(weapon)].Warhead;
					if (warhead >= 0)
					{
						const uint8_t* pWarhead = pWarheadRecords + static_cast<size_t>(warhead) * WarheadSize;
						key = Fnv1a64(zeroId, IdSize, key);
						key = Fnv1a64(pWarhead + IdSize, WarheadSize - IdSize, key);
					}
				}

				keys[index] = key;
			}

			// The index space: the four counts, the weapon and warhead counts, then every 24-byte ID in order.
			uint64_t hash = Fnv1a64(payload + 4, 16);
			hash = Fnv1a64(payload + 28, 8, hash);
			const uint8_t* pRecord = payload + TableHeaderSize;
			for (uint64_t i = 0; i < typeCount; ++i, pRecord += TypeSize)
				hash = Fnv1a64(pRecord, IdSize, hash);

			for (uint64_t i = 0; i < weaponCount; ++i, pRecord += WeaponSize)
				hash = Fnv1a64(pRecord, IdSize, hash);

			for (uint64_t i = 0; i < warheadCount; ++i, pRecord += WarheadSize)
				hash = Fnv1a64(pRecord, IdSize, hash);

			int offset = 0;
			for (int kind = 0; kind < Kinds; ++kind)
			{
				this->Counts[kind] = counts[kind];
				this->Offsets[kind] = offset;
				offset += counts[kind];
			}

			this->Types = std::move(types);
			this->Keys = std::move(keys);
			this->Weapons = std::move(weapons);
			this->Warheads = std::move(warheads);
			this->Space = hash;
			this->Valid = true;
			return true;
		}

		bool IsValid() const
		{
			return this->Valid;
		}

		uint64_t IndexSpace() const
		{
			return this->Space;
		}

		uint32_t GenerationOf() const
		{
			return this->Generation;
		}

		int CountOfKind(int kind) const
		{
			return kind >= 0 && kind < Kinds ? this->Counts[kind] : 0;
		}

		// The type of a queue's index in its kind, or nullptr outside the kind.
		const TypeRecord* OfKind(int kind, int index) const
		{
			if (index < 0 || index >= this->CountOfKind(kind))
				return nullptr;

			return &this->Types[static_cast<size_t>(this->Offsets[kind] + index)];
		}

		// The trait key of a queue's index in its kind. False outside the kind: such a type has no key.
		bool KeyOfKind(int kind, int index, uint64_t& key) const
		{
			if (index < 0 || index >= this->CountOfKind(kind))
				return false;

			key = this->Keys[static_cast<size_t>(this->Offsets[kind] + index)];
			return true;
		}

		const WeaponRecord* Weapon(int index) const
		{
			return index >= 0 && static_cast<size_t>(index) < this->Weapons.size() ? &this->Weapons[static_cast<size_t>(index)] : nullptr;
		}

		const WarheadRecord* Warhead(int index) const
		{
			return index >= 0 && static_cast<size_t>(index) < this->Warheads.size() ? &this->Warheads[static_cast<size_t>(index)] : nullptr;
		}

	private:
		void Clear()
		{
			this->Valid = false;
			this->Space = 0;
			for (int kind = 0; kind < Kinds; ++kind)
			{
				this->Counts[kind] = 0;
				this->Offsets[kind] = 0;
			}

			this->Types.clear();
			this->Keys.clear();
			this->Weapons.clear();
			this->Warheads.clear();
		}

		// An ID of 24 bytes: not empty, and only zeros after its end.
		static bool IsGoodId(const uint8_t* pId)
		{
			if (pId[0] == 0)
				return false;

			bool ended = false;
			for (int i = 0; i < IdSize; ++i)
			{
				if (pId[i] == 0)
					ended = true;
				else if (ended)
					return false;
			}

			return true;
		}

		static bool IsGoodIndex(int16_t index, uint64_t count)
		{
			return index == -1 || (index >= 0 && static_cast<uint64_t>(index) < count);
		}

		// Flags 12 only for units, 13 to 17 only for infantry, 18 to 28 only for buildings; the building fields of
		// other kinds at -1 or 0; every index in its table.
		static bool IsGoodType(const TypeRecord& type, int kind, uint64_t weapons, int buildings, int units)
		{
			const uint32_t common = (1u << 12) - 1;
			uint32_t allowed = common;
			if (kind == KindBuilding)
				allowed |= ((1u << 11) - 1) << 18;
			else if (kind == KindInfantry)
				allowed |= ((1u << 5) - 1) << 13;
			else if (kind == KindUnit)
				allowed |= 1u << 12;

			if ((type.Flags & ~allowed) != 0)
				return false;

			if (kind != KindBuilding)
			{
				if (type.Values[ValueBuildCat] != -1 || type.Values[ValueFactory] != -1 || type.Values[ValueSuperWeapon] != -1)
					return false;

				if (type.Values[ValuePowerBonus] != 0 || type.Values[ValuePowerDrain] != 0 || type.Values[ValueNumberOfDocks] != 0
					|| type.Values[ValueProduceCashAmount] != 0)
				{
					return false;
				}
			}

			for (int weapon = 0; weapon < 4; ++weapon)
			{
				if (!IsGoodIndex(type.Weapons[weapon], weapons))
					return false;
			}

			return IsGoodIndex(type.DeploysInto, static_cast<uint64_t>(buildings)) && IsGoodIndex(type.UndeploysInto, static_cast<uint64_t>(units))
				&& IsGoodIndex(type.FreeUnit, static_cast<uint64_t>(units));
		}

		bool Valid = false;
		uint32_t Generation = 0;
		uint64_t Space = 0;
		int Counts[Kinds] {};
		int Offsets[Kinds] {};
		std::vector<TypeRecord> Types;
		// The trait key of each type, in the order of Types.
		std::vector<uint64_t> Keys;
		std::vector<WeaponRecord> Weapons;
		std::vector<WarheadRecord> Warheads;
	};

	// The feature hash of features.rs feature_hash for variant 0: the byte 0, then each name followed by a 0 byte. The
	// Factory columns are named factory_is_<value> for the model's first 7 values, and factory_unused<column> after.
	inline uint64_t FeatureHash(const int32_t* pFactories, int factoryCount)
	{
		const uint8_t zero = 0;
		uint64_t hash = Fnv1a64(&zero, 1);
		for (int column = 0; column < FeatureCount; ++column)
		{
			const char* pName = FeatureNames[column];
			char built[32];
			if (!pName)
			{
				const int factory = column - FactoryNameAt;
				const char* pPrefix = factory < factoryCount ? "factory_is_" : "factory_unused";
				int64_t number = factory < factoryCount ? pFactories[factory] : factory;
				size_t length = std::strlen(pPrefix);
				std::memcpy(built, pPrefix, length);
				if (number < 0)
				{
					built[length++] = '-';
					number = -number;
				}

				char digits[24];
				int digitCount = 0;
				do
				{
					digits[digitCount++] = static_cast<char>('0' + number % 10);
					number /= 10;
				}
				while (number != 0);

				while (digitCount > 0)
					built[length++] = digits[--digitCount];

				built[length] = 0;
				pName = built;
			}

			hash = Fnv1a64(pName, std::strlen(pName) + 1, hash);
		}

		return hash;
	}

	// One dense layer of the model, with its weights kept by input column (Weights[j × Outputs + o]) so that a zero
	// input skips its whole column. Weights and biases are Q16.
	struct DenseLayer
	{
		int Inputs = 0;
		int Outputs = 0;
		std::vector<int32_t> Weights;
		std::vector<int32_t> Biases;
	};

	// acc[o] = b_o × 2^16, in Q32.
	inline void StartLayer(const DenseLayer& layer, int64_t* pAcc)
	{
		for (int o = 0; o < layer.Outputs; ++o)
			pAcc[o] = static_cast<int64_t>(layer.Biases[static_cast<size_t>(o)]) * One;
	}

	// acc[o] += w_oj × x_j for the inputs first to first + count - 1 of the layer. A zero input adds nothing and is
	// skipped. Integer sums are exact, so the order of the terms does not change the result.
	inline void AddColumns(const DenseLayer& layer, int first, const int32_t* pInputs, int count, int64_t* pAcc)
	{
		const int outputs = layer.Outputs;
		for (int j = 0; j < count; ++j)
		{
			const int32_t x = pInputs[j];
			if (x == 0)
				continue;

			const int32_t* pColumn = &layer.Weights[static_cast<size_t>(first + j) * static_cast<size_t>(outputs)];
			for (int o = 0; o < outputs; ++o)
				pAcc[o] += static_cast<int64_t>(pColumn[o]) * x;
		}
	}

	// y = round_shift(acc, 16) saturated to int32, then ReLU where the school has one.
	inline void FinishLayer(const int64_t* pAcc, int count, bool relu, int32_t* pOut)
	{
		for (int o = 0; o < count; ++o)
		{
			const int32_t value = SaturateInt32(RoundShift(pAcc[o], 16));
			pOut[o] = relu && value < 0 ? 0 : value;
		}
	}

	// A standardized column: the file's mean in Q16 and its deviation as a divisor.
	struct Column
	{
		int64_t Mean = 0;
		Divisor Scale;
	};

	// z = (x - mean) / deviation; a deviation of 0 gives 0.
	inline int32_t Standardize(int64_t value, const Column& column)
	{
		return Divide(Clamp64(value, ValueLimit) - column.Mean, column.Scale);
	}

	struct ModelHeader
	{
		char Stamp[17];
		uint64_t RulesSignature, IndexSpace, FeatureHash, Seed;
		uint8_t Queue, Variant;
		uint32_t BestEpoch, TemperatureBits;
		int32_t TauQ16;
		int FactoryCount;
	};

	// Reads the model file in order and remembers where it is cut.
	class FileReader
	{
	public:
		FileReader(const uint8_t* bytes, size_t size) : Bytes(bytes), Size(size)
		{ }

		// The next count bytes, or nullptr when the file ends before them.
		const uint8_t* Take(size_t count)
		{
			if (count > this->Size - this->At)
				return nullptr;

			const uint8_t* pAt = this->Bytes + this->At;
			this->At += count;
			return pAt;
		}

		size_t Left() const
		{
			return this->Size - this->At;
		}

	private:
		const uint8_t* Bytes;
		size_t Size;
		size_t At = 0;
	};

	// The caller's checks of the bytes before Load: unreadable or over 4 MiB, then the FNV that the trainer sent.
	inline Refusal CheckBytes(const uint8_t* bytes, size_t size, uint64_t expectedFnv)
	{
		if (!bytes || size > MaxModelSize)
			return RefusalUnreadable;

		return Fnv1a64(bytes, size) == expectedFnv ? RefusalNone : RefusalFileHash;
	}

	class Runner;

	class Model
	{
	public:
		// Reads a model file of the school and checks it, in this order: a queue that step 4 answers, size, magic and
		// version, stamp, rules signature, index space, feature hash, queue, variant and shape, parameter count, the end
		// of the file, weights and biases, calibration. A file that is cut where a check needs its bytes is refused as cut.
		// On a refusal nothing is loaded.
		Refusal Load(const uint8_t* bytes, size_t size, uint8_t queue, const char* const* stamps, size_t stampCount,
			uint64_t rulesSignature, const TypeTable& table)
		{
			this->Clear();
			if (queue != QueueInfantry && queue != QueueVehicles)
				return RefusalQueue;

			if (!bytes || size > MaxModelSize)
				return RefusalUnreadable;

			const size_t magicBytes = size < 8 ? size : 8;
			if (std::memcmp(bytes, "SHSCHOOL", magicBytes) != 0)
				return RefusalMagic;

			FileReader reader(bytes, size);
			const uint8_t* pFixed = reader.Take(12);
			if (!pFixed)
				return RefusalCut;

			// A file of input set 1 (version 1) has no recent-pick columns: refused as magic or version (spec 24 §18.6).
			if (ReadU32(pFixed + 8) != ModelVersion)
				return RefusalMagic;

			// Stamp to the number of factory values: 92 bytes.
			const uint8_t* pHead = reader.Take(92);
			if (!pHead)
				return RefusalCut;

			ModelHeader head {};
			size_t stampLength = 0;
			while (stampLength < 16 && pHead[stampLength] != 0)
				++stampLength;

			std::memcpy(head.Stamp, pHead, stampLength);
			head.Stamp[stampLength] = 0;
			bool stampAccepted = false;
			for (size_t i = 0; i < stampCount && !stampAccepted; ++i)
				stampAccepted = stamps && stamps[i] && std::strcmp(stamps[i], head.Stamp) == 0;

			if (!stampAccepted)
				return RefusalStamp;

			head.RulesSignature = ReadU64(pHead + 16);
			if (head.RulesSignature != rulesSignature)
				return RefusalRulesSignature;

			head.IndexSpace = ReadU64(pHead + 24);
			if (!table.IsValid() || head.IndexSpace != table.IndexSpace())
				return RefusalIndexSpace;

			head.FeatureHash = ReadU64(pHead + 32);
			head.Queue = pHead[40];
			head.Variant = pHead[41];
			head.Seed = ReadU64(pHead + 44);
			const uint32_t situationWidth = ReadU32(pHead + 52);
			const uint32_t candidateWidth = ReadU32(pHead + 56);
			head.BestEpoch = ReadU32(pHead + 60);
			const uint8_t* pCalibration = pHead + 64;
			const uint32_t factoryCount = ReadU32(pHead + 88);
			if (factoryCount > reader.Left() / 4)
				return RefusalCut;

			const uint8_t* pFactories = reader.Take(static_cast<size_t>(factoryCount) * 4);
			int32_t factories[FactoryColumns] {};
			const int kept = factoryCount < FactoryColumns ? static_cast<int>(factoryCount) : FactoryColumns;
			for (int i = 0; i < kept; ++i)
				factories[i] = ReadI32(pFactories + 4 * i);

			if (FeatureHash(factories, kept) != head.FeatureHash)
				return RefusalFeatureHash;

			if (head.Queue != queue || head.Variant != 0 || situationWidth != SituationWidth || candidateWidth != CandidateWidth)
				return RefusalShape;

			// The three standardizations, each a list of means and a list of deviations.
			const uint8_t* pStandards[6] {};
			const uint32_t widths[3] = { SituationWidth, StaticWidth, DynamicWidth };
			for (int list = 0; list < 6; ++list)
			{
				const uint8_t* pCount = reader.Take(4);
				if (!pCount)
					return RefusalCut;

				if (ReadU32(pCount) != widths[list / 2])
					return RefusalShape;

				pStandards[list] = reader.Take(static_cast<size_t>(widths[list / 2]) * 4);
				if (!pStandards[list])
					return RefusalCut;
			}

			// The flat parameters, in the order of the school's Layout.
			const uint8_t* pCount = reader.Take(4);
			if (!pCount)
				return RefusalCut;

			const uint32_t layerInputs[7] = { SituationWidth, SituationHidden, CandidateWidth, ChoiceIn, ChoiceHidden, SituationOut + CandidateOut, RuleHidden };
			const uint32_t layerOutputs[7] = { SituationHidden, SituationOut, CandidateOut, ChoiceHidden, 1, RuleHidden, RuleCodes };
			uint32_t layerAt[7] {};
			uint32_t total = 0;
			for (int layer = 0; layer < 7; ++layer)
			{
				layerAt[layer] = total;
				total += layerOutputs[layer] * (layerInputs[layer] + 1);
			}

			total += 2;
			if (ReadU32(pCount) != total)
				return RefusalShape;

			const uint8_t* pParams = reader.Take(static_cast<size_t>(total) * 4);
			if (!pParams)
				return RefusalCut;

			if (reader.Left() != 0)
				return RefusalCut;

			// Weights, biases and standardizations: finite, weights below 64 and biases below 32768 in Q16.
			DenseLayer layers[5];
			for (int layer = 0; layer < 5; ++layer)
			{
				DenseLayer& dense = layers[layer];
				dense.Inputs = static_cast<int>(layerInputs[layer]);
				dense.Outputs = static_cast<int>(layerOutputs[layer]);
				dense.Weights.resize(static_cast<size_t>(dense.Inputs) * static_cast<size_t>(dense.Outputs));
				dense.Biases.resize(static_cast<size_t>(dense.Outputs));
				const uint8_t* pWeights = pParams + 4 * static_cast<size_t>(layerAt[layer]);
				for (int o = 0; o < dense.Outputs; ++o)
				{
					for (int j = 0; j < dense.Inputs; ++j)
					{
						const uint32_t bits = ReadU32(pWeights + 4 * (static_cast<size_t>(o) * static_cast<size_t>(dense.Inputs) + static_cast<size_t>(j)));
						const int64_t weight = FloatToQ16(bits);
						if (!IsFiniteFloat(bits) || weight >= WeightLimit || weight <= -WeightLimit)
							return RefusalWeights;

						dense.Weights[static_cast<size_t>(j) * static_cast<size_t>(dense.Outputs) + static_cast<size_t>(o)] = static_cast<int32_t>(weight);
					}
				}

				const uint8_t* pBiases = pWeights + 4 * static_cast<size_t>(dense.Inputs) * static_cast<size_t>(dense.Outputs);
				for (int o = 0; o < dense.Outputs; ++o)
				{
					const uint32_t bits = ReadU32(pBiases + 4 * static_cast<size_t>(o));
					const int64_t bias = FloatToQ16(bits);
					if (!IsFiniteFloat(bits) || bias >= BiasLimit || bias <= -BiasLimit)
						return RefusalWeights;

					dense.Biases[static_cast<size_t>(o)] = static_cast<int32_t>(bias);
				}
			}

			std::vector<Column> columns[3];
			for (int part = 0; part < 3; ++part)
			{
				columns[part].resize(widths[part]);
				for (uint32_t c = 0; c < widths[part]; ++c)
				{
					const uint32_t mean = ReadU32(pStandards[2 * part] + 4 * c);
					const uint32_t deviation = ReadU32(pStandards[2 * part + 1] + 4 * c);
					if (!IsFiniteFloat(mean) || !IsFiniteFloat(deviation))
						return RefusalWeights;

					columns[part][c].Mean = FloatToQ16(mean);
					columns[part][c].Scale = MakeDivisor(deviation);
				}
			}

			// Calibration of the choice head: temperature above 0, finite and normal; τ from 0.5 to 1.
			const uint32_t temperature = ReadU32(pCalibration);
			const uint32_t tau = ReadU32(pCalibration + 8);
			const int temperatureExponent = static_cast<int>((temperature >> 23) & 0xFF);
			if ((temperature >> 31) != 0 || temperatureExponent == 0 || temperatureExponent == 0xFF)
				return RefusalCalibration;

			if (tau < 0x3F000000u || tau > 0x3F800000u)
				return RefusalCalibration;

			head.TemperatureBits = temperature;
			head.TauQ16 = static_cast<int32_t>(FloatToQ16(tau));
			head.FactoryCount = static_cast<int>(factoryCount);

			this->Head = head;
			this->Factories.fill(0);
			for (int i = 0; i < kept; ++i)
				this->Factories[static_cast<size_t>(i)] = factories[i];

			this->KeptFactories = kept;
			this->Situation1 = std::move(layers[0]);
			this->Situation2 = std::move(layers[1]);
			this->Candidate = std::move(layers[2]);
			this->Choice1 = std::move(layers[3]);
			this->Choice2 = std::move(layers[4]);
			this->SituationColumns = std::move(columns[0]);
			this->StaticColumns = std::move(columns[1]);
			this->DynamicColumns = std::move(columns[2]);
			this->Temperature = MakeDivisor(temperature);
			this->Loaded = true;
			return RefusalNone;
		}

		const ModelHeader& Header() const
		{
			return this->Head;
		}

		bool IsLoaded() const
		{
			return this->Loaded;
		}

	private:
		friend class Runner;

		void Clear()
		{
			++this->Generation;
			this->Loaded = false;
			this->Head = ModelHeader {};
			this->KeptFactories = 0;
			this->Factories.fill(0);
			this->Situation1 = DenseLayer {};
			this->Situation2 = DenseLayer {};
			this->Candidate = DenseLayer {};
			this->Choice1 = DenseLayer {};
			this->Choice2 = DenseLayer {};
			this->SituationColumns.clear();
			this->StaticColumns.clear();
			this->DynamicColumns.clear();
			this->Temperature = Divisor {};
		}

		bool Loaded = false;
		uint32_t Generation = 0;
		ModelHeader Head {};
		std::array<int32_t, FactoryColumns> Factories {};
		int KeptFactories = 0;
		DenseLayer Situation1;
		DenseLayer Situation2;
		DenseLayer Candidate;
		DenseLayer Choice1;
		DenseLayer Choice2;
		std::vector<Column> SituationColumns;
		std::vector<Column> StaticColumns;
		std::vector<Column> DynamicColumns;
		Divisor Temperature;
	};

	// What the WITHOUT encoding of a candidate may read. Flags: only 2 (in production), 4 (the yard builds it) and 8
	// (only a deployer builds it) are read. Owned 65535 is «not known».
	struct Candidate
	{
		int16_t TypeIndex;
		uint8_t Flags;
		uint16_t Owned;
	};

	// One earlier stored pick of the house in the queue: its final type index in the queue's kind and its record frame.
	struct RecentPick
	{
		int16_t FinalType;
		uint32_t Frame;
	};

	// What the WITHOUT encoding of a pick may read (the school's WithoutPick). Inputs 208 to 229 are never read.
	// Recent holds E(P) of spec 24 §18.1 cut to its last RecentPicks entries, oldest first: the house's earlier stored
	// picks of the queue, never the pick itself or a later one.
	struct PickView
	{
		uint8_t Queue;
		int8_t Inputs[256];
		int32_t Money;
		uint32_t Conditions;
		uint8_t Difficulty, Archetype, Expert, Policy;
		uint32_t Frame;
		const Candidate* Candidates;
		int Count;
		const RecentPick* Recent;
		int RecentCount;
	};

	// Every value of one answer, for the golden picks: raw values in Q16 before standardizing, standardized values,
	// candidate rows of 227 static then 11 dynamic values, and the scores.
	struct Trace
	{
		std::vector<int64_t> RawSituation, RawCandidates;
		std::vector<int32_t> Situation, Rows, Scores;
	};

	struct Answer
	{
		int Index = -1;
		int32_t ConfidenceQ16 = 0;
		uint8_t Error = ErrorNone;
	};

	class Runner
	{
	public:
		// Forgets the static parts of the match.
		void Reset()
		{
			this->CachedModel = nullptr;
			this->CachedTable = nullptr;
			this->ModelGeneration = 0;
			this->TableGeneration = 0;
			this->Slots.clear();
			this->Parts.clear();
		}

		// The school's choice for one pick: the first candidate with the largest score, and the confidence of spec 26
		// §7.5. It reads only its arguments and this runner's cache of static parts.
		Answer Run(const Model& model, const TypeTable& table, const PickView& pick, Trace* pTrace = nullptr)
		{
			Answer answer;
			if (!model.Loaded || pick.Queue != model.Head.Queue || (pick.Queue != QueueInfantry && pick.Queue != QueueVehicles))
			{
				answer.Error = ErrorWrongKind;
				return answer;
			}

			const int kind = pick.Queue == QueueInfantry ? KindInfantry : KindUnit;
			const int count = pick.Count;
			// A recent list that the recorder cannot make is an error of the pick's inputs, as a bad candidate list is.
			if (!pick.Candidates || count < 1 || count > MaxCandidates || pick.RecentCount < 0 || pick.RecentCount > RecentPicks
				|| (pick.RecentCount > 0 && !pick.Recent))
			{
				answer.Error = ErrorCandidates;
				return answer;
			}

			const int typeCount = table.CountOfKind(kind);
			for (int i = 0; i < count; ++i)
			{
				const int type = pick.Candidates[i].TypeIndex;
				if (type < 0 || type >= typeCount)
				{
					answer.Error = ErrorTypeOutOfTable;
					return answer;
				}
			}

			if (this->CachedModel != &model || this->ModelGeneration != model.Generation || this->CachedTable != &table
				|| this->TableGeneration != table.GenerationOf())
			{
				this->Reset();
				this->CachedModel = &model;
				this->CachedTable = &table;
				this->ModelGeneration = model.Generation;
				this->TableGeneration = table.GenerationOf();
			}

			if (this->Slots.size() != static_cast<size_t>(typeCount))
				this->Slots.assign(static_cast<size_t>(typeCount), -1);

			// The static part of every candidate's type, once per match.
			for (int i = 0; i < count; ++i)
			{
				const int type = pick.Candidates[i].TypeIndex;
				if (this->Slots[static_cast<size_t>(type)] >= 0)
					continue;

				StaticPart part;
				const uint8_t error = BuildStatic(model, table, *table.OfKind(kind, type), part);
				if (error != ErrorNone)
				{
					answer.Error = error;
					return answer;
				}

				this->Slots[static_cast<size_t>(type)] = static_cast<int32_t>(this->Parts.size());
				this->Parts.push_back(part);
			}

			// The situation (274 values).
			int64_t* pRaw = this->RawSituation;
			int column = 0;
			for (int input = 0; input < InputCount; ++input)
			{
				if (input < AdviceFirst || input > AdviceLast)
					pRaw[column++] = RoundDivide(static_cast<int64_t>(pick.Inputs[input]) * One, 127);
			}

			const int64_t money = pick.Money;
			const int64_t moneyLog = RoundDivide(Ln16(1 + (money < 0 ? -money : money)), 10);
			pRaw[column++] = money < 0 ? -moneyLog : moneyLog;
			pRaw[column++] = money < 0 ? One : 0;
			for (int bit = 0; bit < 11; ++bit)
				pRaw[column++] = ((pick.Conditions >> bit) & 1) ? One : 0;

			column = OneHot(pRaw, column, 3, pick.Difficulty < 3 ? pick.Difficulty : 2);
			column = OneHot(pRaw, column, 11, pick.Archetype < 10 ? pick.Archetype : 10);
			for (int expert = 0; expert < 10; ++expert)
				pRaw[column++] = pick.Expert == expert ? One : 0;

			for (int policy = 0; policy < 2; ++policy)
				pRaw[column++] = pick.Policy == policy ? One : 0;

			pRaw[column++] = RoundDivide(Ln16(static_cast<int64_t>(pick.Frame) + 1), 12);

			for (int c = 0; c < SituationWidth; ++c)
				this->Situation[c] = Standardize(pRaw[c], model.SituationColumns[static_cast<size_t>(c)]);

			// The situation tower, then the part of the choice layer that only reads s, once per call.
			int64_t hiddenAcc[SituationHidden];
			StartLayer(model.Situation1, hiddenAcc);
			AddColumns(model.Situation1, 0, this->Situation, SituationWidth, hiddenAcc);
			int32_t hidden[SituationHidden];
			FinishLayer(hiddenAcc, SituationHidden, true, hidden);

			int64_t outAcc[SituationOut];
			StartLayer(model.Situation2, outAcc);
			AddColumns(model.Situation2, 0, hidden, SituationHidden, outAcc);
			int32_t situationOut[SituationOut];
			FinishLayer(outAcc, SituationOut, true, situationOut);

			int64_t choiceBase[ChoiceHidden];
			StartLayer(model.Choice1, choiceBase);
			AddColumns(model.Choice1, 0, situationOut, SituationOut, choiceBase);

			// Costs of the candidates, for cost_against_money and cost_rank.
			int64_t costs[MaxCandidates];
			for (int i = 0; i < count; ++i)
			{
				const int64_t cost = table.OfKind(kind, pick.Candidates[i].TypeIndex)->Values[ValueCost];
				costs[i] = cost > 0 ? cost : 0;
			}

			const int64_t moneyTerm = Ln16((money > 0 ? money : 0) + 1);
			const int64_t countLog = Ln16(count);

			// The keys of the earlier finals (spec 24 §18.6), once per call. A final outside the queue's kind has no key:
			// it never matches, and it still takes its place among the last five.
			uint64_t recentKeys[RecentPicks] {};
			bool recentKeyed[RecentPicks] {};
			for (int r = 0; r < pick.RecentCount; ++r)
				recentKeyed[r] = table.KeyOfKind(kind, pick.Recent[r].FinalType, recentKeys[r]);

			const int last = pick.RecentCount - 1;
			const bool sameWindow = last >= 0 && pick.Recent[last].Frame / RecentWindowFrames == pick.Frame / RecentWindowFrames;
			if (pTrace)
			{
				pTrace->RawSituation.assign(pRaw, pRaw + SituationWidth);
				pTrace->Situation.assign(this->Situation, this->Situation + SituationWidth);
				pTrace->RawCandidates.resize(static_cast<size_t>(count) * CandidateWidth);
				pTrace->Rows.resize(static_cast<size_t>(count) * CandidateWidth);
				pTrace->Scores.resize(static_cast<size_t>(count));
			}

			for (int i = 0; i < count; ++i)
			{
				const Candidate& candidate = pick.Candidates[i];
				const StaticPart& part = this->Parts[static_cast<size_t>(this->Slots[static_cast<size_t>(candidate.TypeIndex)])];

				// The dynamic part: 8 values of the pick, then the 3 of its recent picks.
				const bool unknown = candidate.Owned == OwnedUnknown;
				int64_t dynamicRaw[DynamicWidth];
				dynamicRaw[0] = unknown ? 0 : Ln16(static_cast<int64_t>(candidate.Owned) + 1);
				dynamicRaw[1] = unknown ? One : 0;
				dynamicRaw[2] = (candidate.Flags & CandidateInProduction) ? One : 0;
				dynamicRaw[3] = (candidate.Flags & CandidateYardBuilds) ? One : 0;
				dynamicRaw[4] = (candidate.Flags & CandidateDeployerOnly) ? One : 0;
				dynamicRaw[5] = Clamp64(Ln16(costs[i] + 1) - moneyTerm, CostLimit);
				int64_t cheaper = 0;
				for (int j = 0; j < count; ++j)
					cheaper += costs[j] < costs[i] ? 1 : 0;

				dynamicRaw[6] = count > 1 ? RoundDivide(cheaper * One, count - 1) : 0;
				dynamicRaw[7] = countLog;

				// prev, prevwin and hist5 (spec 24 §18.6), by the trait key of the candidate's type, which is in the table.
				uint64_t own = 0;
				table.KeyOfKind(kind, candidate.TypeIndex, own);
				const bool previous = last >= 0 && recentKeyed[last] && recentKeys[last] == own;
				int64_t shared = 0;
				for (int r = 0; r < pick.RecentCount; ++r)
					shared += recentKeyed[r] && recentKeys[r] == own ? 1 : 0;

				dynamicRaw[PickDynamicWidth] = previous ? One : 0;
				dynamicRaw[PickDynamicWidth + 1] = previous && sameWindow ? One : 0;
				dynamicRaw[PickDynamicWidth + 2] = RoundDivide(shared * One, RecentPicks);
				int32_t dynamicRow[DynamicWidth];
				for (int c = 0; c < DynamicWidth; ++c)
					dynamicRow[c] = Standardize(dynamicRaw[c], model.DynamicColumns[static_cast<size_t>(c)]);

				// The candidate tower: the static sums of the type, then the dynamic columns.
				int64_t towerAcc[CandidateOut];
				std::memcpy(towerAcc, part.Tower, sizeof(towerAcc));
				AddColumns(model.Candidate, StaticWidth, dynamicRow, DynamicWidth, towerAcc);
				int32_t tower[CandidateOut];
				FinishLayer(towerAcc, CandidateOut, true, tower);

				// The choice layer on [s; c; s ⊙ c], from its s part, then the score.
				int32_t product[CandidateOut];
				for (int unit = 0; unit < CandidateOut; ++unit)
					product[unit] = SaturateInt32(RoundShift(static_cast<int64_t>(situationOut[unit]) * tower[unit], 16));

				int64_t choiceAcc[ChoiceHidden];
				std::memcpy(choiceAcc, choiceBase, sizeof(choiceAcc));
				AddColumns(model.Choice1, SituationOut, tower, CandidateOut, choiceAcc);
				AddColumns(model.Choice1, SituationOut + CandidateOut, product, CandidateOut, choiceAcc);
				int32_t choiceHidden[ChoiceHidden];
				FinishLayer(choiceAcc, ChoiceHidden, true, choiceHidden);

				int64_t scoreAcc[1];
				StartLayer(model.Choice2, scoreAcc);
				AddColumns(model.Choice2, 0, choiceHidden, ChoiceHidden, scoreAcc);
				int32_t score[1];
				FinishLayer(scoreAcc, 1, false, score);
				this->Scores[i] = score[0];

				if (pTrace)
				{
					const size_t at = static_cast<size_t>(i) * CandidateWidth;
					for (int c = 0; c < StaticWidth; ++c)
					{
						pTrace->RawCandidates[at + static_cast<size_t>(c)] = part.Raw[c];
						pTrace->Rows[at + static_cast<size_t>(c)] = part.Standard[c];
					}

					for (int c = 0; c < DynamicWidth; ++c)
					{
						pTrace->RawCandidates[at + StaticWidth + static_cast<size_t>(c)] = dynamicRaw[c];
						pTrace->Rows[at + StaticWidth + static_cast<size_t>(c)] = dynamicRow[c];
					}

					pTrace->Scores[static_cast<size_t>(i)] = score[0];
				}
			}

			// X: the first candidate with the largest score (the school's top).
			int best = 0;
			for (int i = 1; i < count; ++i)
			{
				if (this->Scores[i] > this->Scores[best])
					best = i;
			}

			// Confidence: 1 / Σ 2^(-(z_max - z_i) / T × log2 e), in Q16.
			int64_t sum = 0;
			for (int i = 0; i < count; ++i)
			{
				const int64_t gap = static_cast<int64_t>(this->Scores[best]) - this->Scores[i];
				const int64_t scaled = Divide(gap, model.Temperature);
				const int64_t power = RoundShift(scaled * Log2eQ30, 30);
				sum += Exp2NegQ30(power);
			}

			answer.Index = best;
			answer.ConfidenceQ16 = static_cast<int32_t>(RoundDivide(int64_t(1) << 46, sum));
			return answer;
		}

	private:
		struct StaticPart
		{
			int64_t Raw[StaticWidth];
			int32_t Standard[StaticWidth];
			// b × 2^16 plus the static columns of the candidate layer, in Q32.
			int64_t Tower[CandidateOut];
		};

		// Sets the one-hot of count columns at column + index and returns the next column.
		static int OneHot(int64_t* pRaw, int column, int count, int index)
		{
			for (int i = 0; i < count; ++i)
				pRaw[column + i] = i == index ? One : 0;

			return column + count;
		}

		// The 227 static values of a type (features.rs candidate_static), standardized, and their candidate-layer sums.
		static uint8_t BuildStatic(const Model& model, const TypeTable& table, const TypeRecord& type, StaticPart& part)
		{
			int64_t* pRaw = part.Raw;
			int column = 0;
			const int logValues[15] =
			{
				ValueCost, ValueStrength, ValueTechLevel, ValueSpeed, ValueSight, ValueSensorsSight, ValuePassengers, ValueSize,
				ValueSizeLimit, ValueStorage, ValueWeaponCount, ValuePowerBonus, ValuePowerDrain, ValueNumberOfDocks,
				ValueProduceCashAmount
			};

			for (int value : logValues)
				pRaw[column++] = SignedLog(type.Values[value]);

			pRaw[column++] = type.Values[ValueSuperWeapon] >= 0 ? One : 0;
			for (int bit = 0; bit < TypeFlagCount; ++bit)
				pRaw[column++] = type.Has(bit) ? One : 0;

			const int armor = type.Values[ValueArmor];
			column = OneHot(pRaw, column, 12, armor >= 0 && armor <= 10 ? armor : 11);
			const int zone = type.Values[ValueMovementZone];
			column = OneHot(pRaw, column, 15, zone >= 0 && zone <= 13 ? zone : 14);
			const int speedType = type.Values[ValueSpeedType];
			column = OneHot(pRaw, column, 10, speedType >= -1 && speedType <= 7 ? speedType + 1 : 9);
			const int buildCat = type.Values[ValueBuildCat];
			column = OneHot(pRaw, column, 8, buildCat >= -1 && buildCat <= 5 ? buildCat + 1 : 7);
			int factory = FactoryColumns;
			for (int i = 0; i < model.KeptFactories && factory == FactoryColumns; ++i)
			{
				if (model.Factories[static_cast<size_t>(i)] == type.Values[ValueFactory])
					factory = i;
			}

			column = OneHot(pRaw, column, 8, factory);

			for (int slot = 0; slot < 4; ++slot)
			{
				const WeaponRecord* pWeapon = table.Weapon(type.Weapons[slot]);
				if (!pWeapon)
				{
					for (int i = 0; i < 30; ++i)
						pRaw[column++] = 0;

					continue;
				}

				pRaw[column++] = One;
				for (int value = 0; value < 8; ++value)
					pRaw[column++] = static_cast<int64_t>(pWeapon->Values[value]) * One;

				for (int bit = 0; bit < 3; ++bit)
					pRaw[column++] = ((pWeapon->ProjectileFlags >> bit) & 1) ? One : 0;

				const WarheadRecord* pWarhead = table.Warhead(pWeapon->Warhead);
				if (pWarhead)
				{
					for (int number = 0; number < WarheadNumbers; ++number)
						pRaw[column++] = FloatToQ16(pWarhead->Numbers[number]);

					for (int bit = 0; bit < 4; ++bit)
						pRaw[column++] = ((pWarhead->Flags >> bit) & 1) ? One : 0;
				}
				else
				{
					for (int i = 0; i < WarheadNumbers + 4; ++i)
						pRaw[column++] = 0;
				}

				// rate = damage × burst × 100 / max(rof, 1).
				const int64_t product = static_cast<int64_t>(pWeapon->Values[0]) * pWeapon->Values[2];
				if (product > RateProductLimit || product < -RateProductLimit)
					return ErrorSaturation;

				const int64_t rof = pWeapon->Values[3] > 1 ? pWeapon->Values[3] : 1;
				pRaw[column++] = RoundDivide(product * 100 * One, rof);
			}

			const TypeRecord* pDeploys = table.OfKind(KindBuilding, type.DeploysInto);
			pRaw[column++] = pDeploys ? One : 0;
			pRaw[column++] = pDeploys && pDeploys->Has(FlagConstructionYard) ? One : 0;
			pRaw[column++] = pDeploys && pDeploys->Has(FlagRefinery) ? One : 0;
			pRaw[column++] = pDeploys && pDeploys->Has(FlagIsBaseDefense) ? One : 0;
			pRaw[column++] = pDeploys && pDeploys->Values[ValuePowerBonus] > pDeploys->Values[ValuePowerDrain] ? One : 0;
			pRaw[column++] = pDeploys && pDeploys->Values[ValueFactory] >= 0 ? One : 0;
			pRaw[column++] = type.UndeploysInto >= 0 ? One : 0;
			const TypeRecord* pFree = table.OfKind(KindUnit, type.FreeUnit);
			pRaw[column++] = pFree ? One : 0;
			pRaw[column++] = pFree && pFree->Has(FlagHarvester) ? One : 0;

			for (int c = 0; c < StaticWidth; ++c)
				part.Standard[c] = Standardize(pRaw[c], model.StaticColumns[static_cast<size_t>(c)]);

			StartLayer(model.Candidate, part.Tower);
			AddColumns(model.Candidate, 0, part.Standard, StaticWidth, part.Tower);
			return ErrorNone;
		}

		const Model* CachedModel = nullptr;
		const TypeTable* CachedTable = nullptr;
		uint32_t ModelGeneration = 0;
		uint32_t TableGeneration = 0;
		// Index into Parts of each type of the kind, -1 before its first use.
		std::vector<int32_t> Slots;
		std::vector<StaticPart> Parts;
		int64_t RawSituation[SituationWidth] {};
		int32_t Situation[SituationWidth] {};
		int32_t Scores[MaxCandidates] {};
	};
}
