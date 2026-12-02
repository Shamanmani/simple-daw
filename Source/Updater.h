#pragma once
#include "Common.h"

#ifndef SDAW_BUILD_ID
 #define SDAW_BUILD_ID "dev"
#endif

// In-app updates: the GitHub build publishes the installer as the "latest" release and writes
// the commit it was built from into the release text. The app compares that with its own build id.
namespace updater
{
    struct Info
    {
        bool ok = false;
        String error;
        String latestId;       // commit id of the newest published build
        String downloadUrl;    // direct link to SimpleDAW-Setup.exe
    };

    inline String currentId() { return String (SDAW_BUILD_ID); }
    inline bool isDevBuild()  { return currentId() == "dev"; }
    inline String shortId (const String& id) { return id.substring (0, 7); }

    // A plain text log in the temp folder, so a failed update can be diagnosed afterwards.
    inline File logFile()          { return File::getSpecialLocation (File::tempDirectory).getChildFile ("SimpleDAW-update.log"); }
    inline File installerLogFile() { return File::getSpecialLocation (File::tempDirectory).getChildFile ("SimpleDAW-setup.log"); }
    inline void log (const String& msg)
    {
        logFile().appendText (Time::getCurrentTime().toString (true, true, true, true) + "  " + msg + "\n");
    }

    // Written just before the installer starts; the next start checks whether the update really arrived.
    inline File pendingFile() { return File::getSpecialLocation (File::tempDirectory).getChildFile ("SimpleDAW-update-pending.txt"); }
    inline void writePending (const String& targetId) { pendingFile().replaceWithText (targetId); }

    // Returns the id we expected to become (empty if no update was pending), and clears the marker.
    inline String takePending()
    {
        const auto f = pendingFile();
        if (! f.existsAsFile()) return {};
        const auto id = f.loadFileAsString().trim();
        f.deleteFile();
        return id;
    }

    inline Info fetchLatest()
    {
        Info info;
        int status = 0;
        const URL url ("https://api.github.com/repos/Shamanmani/simple-daw/releases/tags/latest");
        auto stream = url.createInputStream (URL::InputStreamOptions (URL::ParameterHandling::inAddress)
                                                 .withConnectionTimeoutMs (10000)
                                                 .withStatusCode (&status)
                                                 .withExtraHeaders ("User-Agent: SimpleDAW\r\nAccept: application/vnd.github+json\r\n"));
        if (stream == nullptr)
        {
            log ("fetchLatest: no stream, status " + String (status));
            info.error = "Could not reach GitHub. Check your internet connection.";
            return info;
        }
        if (status == 404)
        {
            info.error = "The update source was not found (is the repository public?).";
            return info;
        }
        if (status != 0 && status != 200)
        {
            info.error = "GitHub answered with status " + String (status) + ".";
            return info;
        }

        const var json = JSON::parse (stream->readEntireStreamAsString());
        const String body = json["body"].toString();
        info.latestId = body.fromFirstOccurrenceOf ("commit:", false, false).trim().substring (0, 40).trim();

        if (auto* assets = json["assets"].getArray())
            for (auto& a : *assets)
                if (a["name"].toString().endsWithIgnoreCase (".exe"))
                    info.downloadUrl = a["browser_download_url"].toString();

        if (info.latestId.isEmpty() || info.downloadUrl.isEmpty())
        {
            info.error = "The release does not contain update information yet.";
            return info;
        }
        info.ok = true;
        log ("fetchLatest: installed " + currentId() + ", latest " + info.latestId);
        return info;
    }

    inline bool isNewer (const Info& i)
    {
        return ! isDevBuild() && ! i.latestId.equalsIgnoreCase (currentId());
    }

    // progress gets 0..1 and returns false to cancel
    inline bool download (const String& urlString, const File& dest, const std::function<bool (double)>& progress, String& error)
    {
        auto stream = URL (urlString).createInputStream (URL::InputStreamOptions (URL::ParameterHandling::inAddress)
                                                              .withConnectionTimeoutMs (15000)
                                                              .withNumRedirectsToFollow (8)
                                                              .withExtraHeaders ("User-Agent: SimpleDAW\r\n"));
        if (stream == nullptr) { error = "Could not start the download."; return false; }

        dest.deleteFile();
        FileOutputStream out (dest);
        if (out.failedToOpen()) { error = "Could not write to " + dest.getFullPathName(); return false; }

        const int64 total = stream->getTotalLength();
        int64 got = 0;
        char buf[65536];
        for (;;)
        {
            const int n = stream->read (buf, (int) sizeof (buf));
            if (n < 0) { error = "The download was interrupted."; return false; }
            if (n == 0) break;
            out.write (buf, (size_t) n);
            got += n;
            if (progress && ! progress (total > 0 ? (double) got / (double) total : 0.0))
            {
                error = "Cancelled.";
                return false;
            }
        }
        out.flush();
        log ("download: " + String (got) + " bytes of " + String (total));
        if (got < 100000 || (total > 0 && got != total)) { error = "The downloaded file is incomplete."; return false; }
        return true;
    }
}
