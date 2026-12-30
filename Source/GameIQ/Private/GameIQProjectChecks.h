// Copyright Buckley Builds LLC. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameIQDocsExtract.h"
#include "GameIQFileWalk.h"
#include "GameIQJson.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonSerializer.h"
#include "SQLiteDatabase.h"

/**
 * Editor-free project checks shared by Doctor, the editor subsystem and the agent-config command
 * (inline, GameIQFileWalk.h pattern). Everything here reads files only: no asset loads, no
 * Asset Registry, so the same answers come out of the query CLI (scripts/gameiq_query.py), which
 * mirrors this logic in Python.
 */

/** Docs staleness fingerprint (issue #29) — same idea as GameIQCppFingerprint, over doc files. */
namespace GameIQDocsFingerprint
{
	inline FString FingerprintPath(const FString& Root)
	{
		return FPaths::Combine(Root, TEXT(".gameiq"), TEXT("extract"), TEXT("docs.fingerprint"));
	}

	/** The folder the docs stage scans: gameiq.config.json `docsPath`, else the project root. */
	inline FString DocsRoot(const FString& Root)
	{
		const FString DocsPath = GameIQWalk::LoadDocsPath(Root);
		if (DocsPath.IsEmpty()) { return Root; }
		return FPaths::ConvertRelativePathToFull(FPaths::IsRelative(DocsPath) ? FPaths::Combine(Root, DocsPath) : DocsPath);
	}

	/** The doc files the docs stage would read (same walk, same Plugins/ and caption skips). */
	inline TArray<FString> DocFiles(const FString& Root)
	{
		const FString DocsRootDir = DocsRoot(Root);
		TArray<FString> Out;
		if (!IFileManager::Get().DirectoryExists(*DocsRootDir)) { return Out; }
		for (const FString& File : GameIQWalk::WalkFiles(DocsRootDir, GameIQDocsExtract::DocExts()))
		{
			const FString Rel = GameIQWalk::RelPath(DocsRootDir, File);
			if (Rel.StartsWith(TEXT("Plugins/")) || Rel.EndsWith(TEXT(".caption.txt"))) { continue; }
			Out.Add(File);
		}
		Out.Sort();
		return Out;
	}

	/** MD5 of (relpath|size|mtime) over the doc files. Stat-only. */
	inline FString Compute(const FString& Root)
	{
		const FString DocsRootDir = DocsRoot(Root);
		IFileManager& FM = IFileManager::Get();
		FString Manifest;
		for (const FString& File : DocFiles(Root))
		{
			const FFileStatData Stat = FM.GetStatData(*File);
			Manifest += FString::Printf(TEXT("%s|%lld|%lld\n"), *GameIQWalk::RelPath(DocsRootDir, File),
				Stat.FileSize, Stat.ModificationTime.GetTicks());
		}
		return FMD5::HashAnsiString(*Manifest);
	}

	inline FString ReadStored(const FString& Root)
	{
		FString Stored;
		FFileHelper::LoadFileToString(Stored, *FingerprintPath(Root));
		return Stored.TrimStartAndEnd();
	}

	inline void Write(const FString& Root, const FString& Fingerprint)
	{
		FFileHelper::SaveStringToFile(Fingerprint, *FingerprintPath(Root), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	/** True when a changed file (absolute path) is one the docs stage reads — the watcher filter. */
	inline bool IsDocFile(const FString& Root, const FString& AbsFile)
	{
		const FString Ext = FString(TEXT(".")) + FPaths::GetExtension(AbsFile).ToLower();
		if (!GameIQDocsExtract::DocExts().Contains(Ext)) { return false; }
		const FString DocsRootDir = DocsRoot(Root);
		FString Rel = AbsFile.Replace(TEXT("\\"), TEXT("/"));
		const FString Prefix = DocsRootDir.Replace(TEXT("\\"), TEXT("/")) / TEXT("");
		if (!Rel.StartsWith(Prefix, ESearchCase::IgnoreCase)) { return false; }
		Rel = Rel.Mid(Prefix.Len());
		if (Rel.StartsWith(TEXT("Plugins/")) || Rel.EndsWith(TEXT(".caption.txt"))) { return false; }
		// Same directory rules as the walk: dot-dirs, build output and config excludes never count.
		TArray<FString> Parts;
		Rel.ParseIntoArray(Parts, TEXT("/"));
		const TArray<FString> Excludes = GameIQWalk::LoadExcludes(DocsRootDir);
		FString Walked = DocsRootDir;
		for (int32 i = 0; i + 1 < Parts.Num(); ++i)
		{
			Walked = Walked / Parts[i];
			if (GameIQWalk::ShouldSkipDirectory(Walked, Parts[i])) { return false; }
			if (GameIQWalk::IsExcluded(Parts[i], GameIQWalk::RelPath(DocsRootDir, Walked), Excludes)) { return false; }
		}
		return true;
	}
}

/** Disk-versus-index gap (issue #35): packages under Content/ against indexed asset ids. */
namespace GameIQDiskGap
{
	/** The level of "/Game/__ExternalActors__/Maps/L/0/AB/XYZ": "/Game/Maps/L" (ULevel::GetActorPackageName
	 *  always adds two hash folders and a name). */
	inline FString LevelOfExternal(const FString& Package)
	{
		return FPaths::GetPath(FPaths::GetPath(FPaths::GetPath(Package))).Replace(TEXT("/__ExternalActors__/"), TEXT("/"));
	}

	struct FDisk
	{
		TSet<FString> Assets;
		TMap<FString, TArray<FString>> External; // level package -> its One-File-Per-Actor packages
		int32 ExternalObjects = 0;               // counted only: actor folders and other non-actor objects
	};

	/** "/Game/..." package names of every .uasset/.umap under <Root>/Content, or only under its folder `Sub`. */
	inline FDisk DiskPackages(const FString& Root, const FString& Sub = FString())
	{
		FDisk Out;
		const FString ContentDir = FPaths::Combine(Root, TEXT("Content"));
		if (!IFileManager::Get().DirectoryExists(*(ContentDir / Sub))) { return Out; }
		for (const TCHAR* Pattern : { TEXT("*.uasset"), TEXT("*.umap") })
		{
			TArray<FString> Files;
			IFileManager::Get().FindFilesRecursive(Files, *(ContentDir / Sub), Pattern, /*Files=*/true, /*Directories=*/false);
			for (const FString& File : Files)
			{
				FString Rel = GameIQWalk::RelPath(ContentDir, File);
				if (Rel.Contains(TEXT("__ExternalObjects__/"))) { ++Out.ExternalObjects; continue; }
				const FString Package = TEXT("/Game/") + FPaths::GetBaseFilename(Rel, /*bRemovePath=*/false);
				if (!Rel.Contains(TEXT("__ExternalActors__/"))) { Out.Assets.Add(Package); }
				else if (Rel.EndsWith(TEXT(".uasset"))) { Out.External.FindOrAdd(LevelOfExternal(Package)).Add(Package); }
			}
		}
		return Out;
	}

	/** Folder bucket for the report: two levels under /Game ("/Game/Adventure_Pack/Meshes"). */
	inline FString FolderOf(const FString& Package)
	{
		TArray<FString> Parts;
		Package.ParseIntoArray(Parts, TEXT("/"));
		if (Parts.Num() >= 4) { return FString::Printf(TEXT("/%s/%s/%s"), *Parts[0], *Parts[1], *Parts[2]); }
		if (Parts.Num() >= 3) { return FString::Printf(TEXT("/%s/%s"), *Parts[0], *Parts[1]); }
		return TEXT("/Game");
	}

	inline TArray<TSharedPtr<FJsonValue>> ToJson(const TArray<FString>& A)
	{
		TArray<TSharedPtr<FJsonValue>> V;
		for (int32 i = 0; i < FMath::Min(A.Num(), 20); ++i) { V.Add(MakeShared<FJsonValueString>(A[i])); }
		return V;
	}

	inline TSharedRef<FJsonObject> Compare(const TSet<FString>& OnDisk, const TSet<FString>& IndexedPackages)
	{
		TMap<FString, int32> MissingByFolder;
		TArray<FString> MissingSample;
		int32 Missing = 0;
		for (const FString& P : OnDisk)
		{
			if (IndexedPackages.Contains(P)) { continue; }
			++Missing;
			MissingByFolder.FindOrAdd(FolderOf(P))++;
			if (MissingSample.Num() < 20) { MissingSample.Add(P); }
		}
		TArray<FString> GoneSample;
		int32 Gone = 0;
		// Only meaningful when the disk walk saw content at all (a DB moved away from its project
		// would otherwise report every asset as gone).
		if (OnDisk.Num() > 0)
		{
			for (const FString& P : IndexedPackages)
			{
				if (OnDisk.Contains(P)) { continue; }
				if (P.Contains(TEXT("/__ExternalActors__/")) || P.Contains(TEXT("/__ExternalObjects__/"))) { continue; }
				++Gone;
				if (GoneSample.Num() < 20) { GoneSample.Add(P); }
			}
		}
		MissingByFolder.ValueSort([](int32 A, int32 B) { return A > B; });

		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetNumberField(TEXT("diskAssets"), OnDisk.Num());
		Out->SetNumberField(TEXT("indexedAssets"), IndexedPackages.Num());
		Out->SetNumberField(TEXT("missingFromIndex"), Missing);
		Out->SetNumberField(TEXT("goneFromDisk"), Gone);
		TArray<TSharedPtr<FJsonValue>> Folders;
		for (const TPair<FString, int32>& F : MissingByFolder)
		{
			if (Folders.Num() >= 25) { break; }
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("folder"), F.Key);
			Row->SetNumberField(TEXT("missing"), F.Value);
			Folders.Add(MakeShared<FJsonValueObject>(Row));
		}
		Out->SetArrayField(TEXT("missingByFolder"), Folders);
		Out->SetArrayField(TEXT("missingSample"), ToJson(MissingSample));
		Out->SetArrayField(TEXT("goneSample"), ToJson(GoneSample));
		return Out;
	}

	/** Order and case (ASCII) of the names do not matter; external_hash in gameiq_query.py gives the same. */
	inline FString ExternalHash(TArray<FString> Names)
	{
		for (FString& Name : Names) { for (TCHAR& C : Name) { if (C >= TEXT('A') && C <= TEXT('Z')) { C += 32; } } }
		Names.Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
		const FTCHARToUTF8 Utf8(*FString::Join(Names, TEXT("\n")));
		return FMD5::HashBytes(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	inline TArray<FString> LevelExternal(const FString& Root, const FString& Level)
	{
		return DiskPackages(Root, TEXT("__ExternalActors__") / Level.RightChop(6)).External.FindRef(Level); // 6: "/Game/"
	}

	/**
	 * What a build did with a level's external actor packages: an edge from the level, so it goes when the
	 * level's rows go. HideExternalRecords keeps it out of the queries. A package that is neither in Actors
	 * nor in NotActors did not load. Null when the level has none on disk.
	 */
	inline TSharedPtr<FJsonObject> MakeExternalRecord(const FString& Root, const FString& Level,
		const TSet<FString>& Actors, const TSet<FString>& NotActors, bool bShallow)
	{
		const TArray<FString> Names = LevelExternal(Root, Level);
		if (Names.Num() == 0) { return nullptr; }
		TArray<FString> Failed = Names.FilterByPredicate([&](const FString& N) { return !bShallow && !Actors.Contains(N) && !NotActors.Contains(N); });
		Failed.Sort();
		const int32 NumOther = Names.FilterByPredicate([&](const FString& N) { return NotActors.Contains(N) && !Actors.Contains(N); }).Num();
		TSharedRef<FJsonObject> Attrs = MakeShared<FJsonObject>();
		Attrs->SetStringField(TEXT("hash"), ExternalHash(Names));
		Attrs->SetNumberField(TEXT("packages"), Names.Num());
		Attrs->SetNumberField(TEXT("actors"), bShallow ? 0 : Names.Num() - NumOther - Failed.Num());
		Attrs->SetNumberField(TEXT("notActors"), NumOther);
		Attrs->SetNumberField(TEXT("failed"), Failed.Num());
		Attrs->SetStringField(TEXT("failedNames"), FString::JoinBy(MakeArrayView(Failed).Left(20), TEXT(", "), [](const FString& N) { return N; }));
		Attrs->SetBoolField(TEXT("shallow"), bShallow);
		TSharedRef<FJsonObject> Edge = GameIQ::MakeEdge(TEXT("asset:") + Level, TEXT("external-packages"), TEXT("external-packages"));
		Edge->SetObjectField(TEXT("attrs"), Attrs);
		return Edge;
	}

	using FRecords = TMap<FString, TSharedPtr<FJsonObject>>; // level package -> attrs of its record

	inline FRecords ReadExternalRecords(FSQLiteDatabase& Db)
	{
		FRecords Out;
		FSQLitePreparedStatement Stmt = Db.PrepareStatement(TEXT("SELECT substr(src, 7), attrs FROM main.edges WHERE type = 'external-packages'"));
		while (Stmt.IsValid() && Stmt.Step() == ESQLitePreparedStatementStepResult::Row)
		{
			FString Level, Attrs;
			Stmt.GetColumnValueByIndex(0, Level);
			Stmt.GetColumnValueByIndex(1, Attrs);
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Attrs), Out.Add(Level));
		}
		return Out;
	}

	/** Shadow `edges` on this connection, so no query sees a record. (VACUUM INTO fails with the view: not for snapshots.) */
	inline void HideExternalRecords(FSQLiteDatabase& Db)
	{
		Db.Execute(TEXT("CREATE TEMP VIEW edges AS SELECT * FROM main.edges WHERE type <> 'external-packages';"));
	}

	/** Why the level's external actors are not fully indexed; empty = fine. While there is a reason, an
	 *  incremental build reads the level again even if its signature is unchanged. */
	inline FString ExternalGap(const TArray<FString>& Names, const TSharedPtr<FJsonObject>& Record)
	{
		if (!Record) { return Names.Num() == 0 ? FString() : FString::Printf(TEXT("%d on disk, no complete record: rebuild"), Names.Num()); }
		if (Record->GetBoolField(TEXT("shallow"))) { return FString::Printf(TEXT("%d under shallowPaths, never read"), Names.Num()); }
		if (Record->GetStringField(TEXT("hash")) != ExternalHash(Names))
		{
			return FString::Printf(TEXT("%d on disk, %d at the last build, not the same packages: rebuild"), Names.Num(), Record->GetIntegerField(TEXT("packages")));
		}
		const int32 Failed = Record->GetIntegerField(TEXT("failed"));
		return Failed == 0 ? FString() : FString::Printf(TEXT("%d did not load, repair and rebuild: %s"), Failed, *Record->GetStringField(TEXT("failedNames")));
	}

	inline TSharedRef<FJsonObject> CompareExternal(const FDisk& Disk, const FRecords& Records, TArray<FString>& Problems)
	{
		int32 WithoutLevel = 0, OnDisk = 0, Actors = 0, NotActors = 0;
		TArray<FString> Broken, NeverRead;
		for (const auto& Pair : Disk.External) { WithoutLevel += Disk.Assets.Contains(Pair.Key) ? 0 : Pair.Value.Num(); }
		for (const FString& Level : Disk.Assets)
		{
			const TArray<FString> Names = Disk.External.FindRef(Level);
			const TSharedPtr<FJsonObject> Record = Records.FindRef(Level);
			OnDisk += Names.Num();
			if (Record) { Actors += Record->GetIntegerField(TEXT("actors")); NotActors += Record->GetIntegerField(TEXT("notActors")); }
			const FString Gap = ExternalGap(Names, Record);
			if (!Gap.IsEmpty()) { (Record && Record->GetBoolField(TEXT("shallow")) ? NeverRead : Broken).Add(Level + TEXT(": ") + Gap); }
		}
		Broken.Sort();
		NeverRead.Sort();
		if (Broken.Num() > 0)
		{
			Problems.Add(FString::Printf(TEXT("rebuild needed for external actors of %d levels (see externalActors.levels) — run GameIQ.Rebuild"), Broken.Num()));
		}
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetNumberField(TEXT("diskPackages"), OnDisk);
		Out->SetNumberField(TEXT("actors"), Actors);
		Out->SetNumberField(TEXT("notActors"), NotActors);
		Out->SetNumberField(TEXT("withoutLevel"), WithoutLevel); // left behind by a deleted level: no build reads them
		Out->SetNumberField(TEXT("externalObjectsNotChecked"), Disk.ExternalObjects);
		Out->SetArrayField(TEXT("levels"), ToJson(Broken));
		Out->SetArrayField(TEXT("neverRead"), ToJson(NeverRead));
		return Out;
	}
}

/** Agent files and .gitignore (issues #26, #37). */
namespace GameIQAgentFiles
{
	inline const TCHAR* BeginMarker() { return TEXT("<!-- BEGIN GameIQ agent guidance -->"); }
	inline const TCHAR* EndMarker() { return TEXT("<!-- END GameIQ agent guidance -->"); }

	inline const TArray<FString>& AgentFileNames()
	{
		static const TArray<FString> Names = {
			TEXT("CLAUDE.md"), TEXT("AGENTS.md"), TEXT("GEMINI.md"), TEXT(".github/copilot-instructions.md") };
		return Names;
	}

	inline bool IsGitRepo(const FString& Root)
	{
		const FString Git = FPaths::Combine(Root, TEXT(".git"));
		return IFileManager::Get().DirectoryExists(*Git) || IFileManager::Get().FileExists(*Git);
	}

	/** True when a .gitignore line ignores the .gameiq folder (".gameiq", "/.gameiq/", ".gameiq/(double star)"). */
	inline bool GitignoreCoversIndex(const FString& Root)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *FPaths::Combine(Root, TEXT(".gitignore")))) { return false; }
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines);
		for (FString L : Lines)
		{
			L.TrimStartAndEndInline();
			L.RemoveFromStart(TEXT("/"));
			L.RemoveFromEnd(TEXT("/**"));
			L.RemoveFromEnd(TEXT("/*"));
			L.RemoveFromEnd(TEXT("/"));
			if (L == TEXT(".gameiq") || L == TEXT("**/.gameiq")) { return true; }
		}
		return false;
	}

	/** Append ".gameiq/" to <Root>/.gitignore when the project is a git repo and it's not covered.
	 *  Returns true if the file was changed. */
	inline bool EnsureGitignore(const FString& Root)
	{
		if (!IsGitRepo(Root) || GitignoreCoversIndex(Root)) { return false; }
		const FString Path = FPaths::Combine(Root, TEXT(".gitignore"));
		FString Text;
		FFileHelper::LoadFileToString(Text, *Path);
		if (!Text.IsEmpty() && !Text.EndsWith(TEXT("\n"))) { Text += TEXT("\n"); }
		Text += TEXT("\n# Unreal Game IQ index (rebuilt locally; never commit)\n.gameiq/\n");
		return FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	inline TSharedRef<FJsonObject> Check(const FString& Root)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Files;
		bool bPresent = false;
		for (const FString& Name : AgentFileNames())
		{
			const FString Path = FPaths::Combine(Root, Name);
			FString Text;
			if (!FFileHelper::LoadFileToString(Text, *Path)) { continue; }
			// An @import line pointing at the sample counts too (GenerateAgentConfig ... import).
			const bool bHas = Text.Contains(BeginMarker()) || Text.Contains(TEXT("AGENTS.md.sample"));
			bPresent |= bHas;
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("file"), Name);
			Row->SetBoolField(TEXT("hasGameIQGuide"), bHas);
			Files.Add(MakeShared<FJsonValueObject>(Row));
		}
		Out->SetArrayField(TEXT("agentFiles"), Files);
		Out->SetBoolField(TEXT("present"), bPresent);
		Out->SetBoolField(TEXT("gitRepo"), IsGitRepo(Root));
		Out->SetBoolField(TEXT("gitignoresIndex"), GitignoreCoversIndex(Root));
		return Out;
	}
}
