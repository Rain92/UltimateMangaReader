#pragma once

#include <QString>

#include <expected>

// What went wrong: the message is for the user, the code for the code that decides what to do about it.
struct Error
{
    enum Code
    {
        // anything else
        Failed,
        // no connection, no answer
        Network,
        // the download took too long
        Timeout,
        Cancelled,
        // the server answered with an error status (httpStatus)
        Http,
        // the response isn't what the source expects (e.g. the site changed)
        Parse,
        // e.g. a chapter without pages, a manga that isn't there anymore
        NotFound,
        // a file couldn't be written or read
        Storage,
        // the app is offline, the download wasn't tried (NetworkManager::isOffline())
        Offline,
    };

    Code code = Failed;
    QString message;
    // of the response that failed, 0 without one
    int httpStatus = 0;

    bool isCancelled() const { return code == Cancelled; }
    // The site says that what was asked for isn't there (not: it couldn't be asked, it had an error).
    bool isGone() const { return code == NotFound || (code == Http && (httpStatus == 404 || httpStatus == 410)); }

    static Error offline() { return {Offline, "Not available offline.", 0}; }
    // The message for the user: one of being offline only says so (a source may have put it into its own).
    QString userMessage() const { return code == Offline ? offline().message : message; }
};

// A value, or the error why there is none.
template <typename T = void>
using Result = std::expected<T, Error>;

inline std::unexpected<Error> Err(Error error)
{
    return std::unexpected(std::move(error));
}

inline std::unexpected<Error> Err(Error::Code code, const QString &message)
{
    return std::unexpected(Error{code, message, 0});
}

inline std::unexpected<Error> Err(const QString &message)
{
    return Err(Error::Failed, message);
}
