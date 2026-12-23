#include "calendar.h"
#include "history.h"
#include "meeting.h"
#include "settings.h"

#include <QApplication>
#include <QDir>
#include <QDesktopServices>
#include <QScopeGuard>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

namespace {

bool writeFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size();
}

QDateTime utc(int y, int m, int d, int hh, int mm, int ss = 0) {
    return QDateTime(QDate(y, m, d), QTime(hh, mm, ss), QTimeZone::utc());
}

class LinkReceiver : public QObject {
    Q_OBJECT
public:
    QUrl opened;
public slots:
    void receive(const QUrl &url) { opened = url; }
};
}


class CalendarTests : public QObject {
    Q_OBJECT

private slots:
    void supportedCallLinks_data() {
        QTest::addColumn<QString>("link");
        QTest::addColumn<QString>("provider");
        QTest::newRow("zoom") << "https://us02web.zoom.us/j/12345?pwd=test" << "Zoom";
        QTest::newRow("zoomgov") << "https://agency.zoomgov.com/w/98765" << "Zoom";
        QTest::newRow("meet") << "https://meet.google.com/abc-defg-hij?authuser=1" << "Google Meet";
        QTest::newRow("meet_lookup") << "https://meet.google.com/lookup/team-room" << "Google Meet";
        QTest::newRow("teams_meetup") << "https://teams.microsoft.com/l/meetup-join/19%3ameeting_abc/0?context=abc"
                                      << "Microsoft Teams";
        QTest::newRow("teams_cloud") << "https://teams.cloud.microsoft/meet/30004" << "Microsoft Teams";
        QTest::newRow("teams_live") << "https://teams.live.com/meet/91234" << "Microsoft Teams";
        QTest::newRow("webex_meet") << "https://demo.webex.com/meet/team" << "Webex";
        QTest::newRow("webex_jphp") << "https://acme.webex.com/acme/j.php?MTID=m123" << "Webex";
        QTest::newRow("slack_huddle") << "https://app.slack.com/huddle/T000/C000" << "Slack Huddle";
        QTest::newRow("facetime") << "https://facetime.apple.com/join#v=1&p=abc" << "FaceTime";
    }

    void supportedCallLinks() {
        QFETCH(QString, link);
        QFETCH(QString, provider);
        const auto start = utc(2026, 12, 23, 15, 0);
        const auto end = start.addSecs(600);
        const auto call = Calendar::extractMeeting(
            QStringLiteral("  Project   sync \n"), start, end,
            {QStringLiteral("https://example.com"), QString{}, QStringLiteral("Join here (%1).").arg(link)});
        QVERIFY(call.has_value());
        QCOMPARE(call->provider, provider);
        QCOMPARE(call->url, QUrl(link, QUrl::StrictMode));
        QCOMPARE(call->title, QStringLiteral("Project sync"));
    }

    void rejectsUnrelatedAndDeceptiveLinks_data() {
        QTest::addColumn<QString>("link");
        const QStringList rejected = {
            QStringLiteral("https://meet.google.com/new"),
            QStringLiteral("https://meet.google.com/"),
            QStringLiteral("https://zoom.us/pricing"),
            QStringLiteral("https://zoom.us.other.com/j/123"),
            QStringLiteral("https://zoom.us@evil.example/j/123"),
            QStringLiteral("https://notzoom.us/j/123"),
            QStringLiteral("file:///etc/passwd"),
            QStringLiteral("zoommtg://zoom.us/j/123"),
            QStringLiteral("https://user@zoom.us/j/123"),
            QStringLiteral("https://@zoom.us/j/123"),
            QStringLiteral("https://zoom.us:8443/j/123"),
            QStringLiteral("http://meet.google.com/abc-defg-hij"),
            QStringLiteral("https://zoom.us\\evil.example/j/123"),
            QStringLiteral("https://facetime.apple.com/join/extra"),
        };
        for (int i = 0; i < rejected.size(); ++i)
            QTest::newRow(qPrintable(QString::number(i))) << rejected[i];
    }

    void rejectsUnrelatedAndDeceptiveLinks() {
        QFETCH(QString, link);
        const auto start = utc(2026, 12, 23, 15, 0);
        QVERIFY(!Calendar::extractMeeting({}, start, start.addSecs(60), {link}).has_value());
    }

    void reminderTimingDeduplicationAndDismissExpiry() {
        const auto now = utc(2026, 12, 23, 15, 0);
        const QString link = QStringLiteral("https://meet.google.com/abc-defg-hij");
        const auto call = Calendar::extractMeeting(QStringLiteral("Team"), now.addSecs(60), now.addSecs(3600), {link});
        const auto dup = Calendar::extractMeeting(QStringLiteral("Team"), now.addSecs(60), now.addSecs(3600),
                                                  {link + QStringLiteral("?authuser=1")});
        const auto next = Calendar::extractMeeting(QStringLiteral("Next"), now.addSecs(120), now.addSecs(600), {link});
        const auto shortCall = Calendar::extractMeeting({}, now.addSecs(260), now.addSecs(290), {link});
        QVERIFY(call && dup && next && shortCall);
        QCOMPARE(shortCall->title, QStringLiteral("Meeting"));

        MeetingReminders reminders;
        QVERIFY(!reminders.next({*call}, now.addSecs(-1)).has_value());
        QCOMPARE(reminders.next({*next, *call}, now), call);
        QVERIFY(!reminders.next({}, now).has_value());

        reminders.dismiss(*call);
        QCOMPARE(reminders.dismissedCount(), 1);
        QVERIFY(!reminders.next({*call, *dup}, now.addSecs(5)).has_value());
        QCOMPARE(reminders.next({*call, *next}, now.addSecs(60)), next);
        QVERIFY(!reminders.next({*next}, now.addSecs(240)).has_value());
        QVERIFY(!reminders.next({*shortCall}, now.addSecs(290)).has_value());

        // Dismissed entry is pruned once event.end passes.
        QVERIFY(!reminders.next({}, now.addSecs(3600)).has_value());
        QCOMPARE(reminders.dismissedCount(), 0);
    }

    void parsesFoldedItemsEscapesValarmAndDuration() {
        // Folded lines with CRLF+space, LF+tab, multi-line URL, escaped \n, nested VALARM.
        const QByteArray ics =
            "BEGIN:VCALENDAR\r\n"
            "VERSION:2.0\r\n"
            "BEGIN:VEVENT\r\n"
            "UID:folded-1@example.com\r\n"
            "DTSTART:20261223T150000Z\r\n"
            "DURATION:PT45M\r\n"
            "SUMMARY:Design\\, Review\r\n"
            "  & Sync\r\n"
            "DESCRIPTION:Agenda\\; details\\nJoin: https://us02web.z\r\n"
            " oom.us/j/555\n"
            "\t1234?pwd=secret\\nNotes after\r\n"
            "BEGIN:VALARM\r\n"
            "ACTION:DISPLAY\r\n"
            "SUMMARY:Alarm title must not overwrite\r\n"
            "DESCRIPTION:https://meet.google.com/aaa-bbbb-ccc\r\n"
            "DURATION:PT5M\r\n"
            "END:VALARM\r\n"
            "END:VEVENT\r\n"
            "END:VCALENDAR\r\n";

        const auto events = Calendar::parseIcs(ics, utc(2026, 12, 23, 14, 59, 30));
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0].title, QStringLiteral("Design, Review & Sync"));
        QCOMPARE(events[0].provider, QStringLiteral("Zoom"));
        QCOMPARE(events[0].url.toString(), QStringLiteral("https://us02web.zoom.us/j/5551234?pwd=secret"));
        QCOMPARE(events[0].start, utc(2026, 12, 23, 15, 0));
        QCOMPARE(events[0].end, utc(2026, 12, 23, 15, 45));
    }

    void handlesLinuxTimezonesWindowsTzidFloatingAndDst() {
        const QTimeZone berlin("Europe/Berlin");
        QVERIFY(berlin.isValid());

        const QByteArray ics =
            "BEGIN:VCALENDAR\r\n"
            "VERSION:2.0\r\n"
            "BEGIN:VTIMEZONE\r\n"
            "TZID:Custom-NY\r\n"
            "X-LIC-LOCATION:America/New_York\r\n"
            "END:VTIMEZONE\r\n"
            // IANA TZID with weekly recurrence across US spring-forward (2026-03-08)
            "BEGIN:VEVENT\r\n"
            "UID:dst-ny@example.com\r\n"
            "DTSTART;TZID=America/New_York:20260302T090000\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=WEEKLY\r\n"
            "SUMMARY:NY Standup\r\n"
            "X-GOOGLE-CONFERENCE:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            // Alias via VTIMEZONE X-LIC-LOCATION
            "BEGIN:VEVENT\r\n"
            "UID:alias-ny@example.com\r\n"
            "DTSTART;TZID=Custom-NY:20260309T100000\r\n"
            "DTEND;TZID=Custom-NY:20260309T103000\r\n"
            "SUMMARY:Custom Alias\r\n"
            "URL:https://demo.webex.com/meet/team\r\n"
            "END:VEVENT\r\n"
            // Windows TZID (Eastern Standard Time -> America/New_York)
            "BEGIN:VEVENT\r\n"
            "UID:win-tz@example.com\r\n"
            "DTSTART;TZID=\"Eastern Standard Time\":20260309T110000\r\n"
            "DTEND;TZID=\"Eastern Standard Time\":20260309T113000\r\n"
            "SUMMARY:Windows TZ\r\n"
            "LOCATION:https://teams.cloud.microsoft/meet/30004\r\n"
            "END:VEVENT\r\n"
            // Floating local time (uses injected localZone = Europe/Berlin, UTC+1 in March before EU DST)
            "BEGIN:VEVENT\r\n"
            "UID:float@example.com\r\n"
            "DTSTART:20260309T170000\r\n"
            "DTEND:20260309T173000\r\n"
            "SUMMARY:Floating Berlin\r\n"
            "LOCATION:https://app.slack.com/huddle/T1/C1\r\n"
            "END:VEVENT\r\n"
            // Unknown TZID -> must fail closed
            "BEGIN:VEVENT\r\n"
            "UID:unknown-tz@example.com\r\n"
            "DTSTART;TZID=Mars/Olympus_Mons:20260309T130000\r\n"
            "DTEND;TZID=Mars/Olympus_Mons:20260309T133000\r\n"
            "SUMMARY:Unknown TZ\r\n"
            "LOCATION:https://meet.google.com/zzz-zzzz-zzz\r\n"
            "END:VEVENT\r\n"
            // Nonexistent spring-forward gap time (2026-03-08 02:30 America/New_York) -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:gap@example.com\r\n"
            "DTSTART;TZID=America/New_York:20260308T023000\r\n"
            "DURATION:PT30M\r\n"
            "SUMMARY:Gap\r\n"
            "LOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            // Ambiguous fall-back fold time (2026-11-01 01:30 America/New_York) -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:fold@example.com\r\n"
            "DTSTART;TZID=America/New_York:20261101T013000\r\n"
            "DURATION:PT30M\r\n"
            "SUMMARY:Fold\r\n"
            "LOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            "END:VCALENDAR\r\n";

        // Before US DST: 2026-03-02 09:00 EST == 14:00 UTC.
        const auto beforeDst = Calendar::parseIcs(ics, utc(2026, 3, 2, 13, 59), berlin);
        QCOMPARE(beforeDst.size(), 1);
        QCOMPARE(beforeDst[0].title, QStringLiteral("NY Standup"));
        QCOMPARE(beforeDst[0].start, utc(2026, 3, 2, 14, 0));

        // After US DST (2026-03-08): 2026-03-09 09:00 EDT == 13:00 UTC!
        const auto afterDst = Calendar::parseIcs(ics, utc(2026, 3, 9, 12, 59), berlin);
        QCOMPARE(afterDst.size(), 1);
        QCOMPARE(afterDst[0].title, QStringLiteral("NY Standup"));
        QCOMPARE(afterDst[0].start, utc(2026, 3, 9, 13, 0));

        // Alias VTIMEZONE: 10:00 EDT == 14:00 UTC.
        const auto aliasEvents = Calendar::parseIcs(ics, utc(2026, 3, 9, 13, 59), berlin);
        QCOMPARE(aliasEvents.size(), 1);
        QCOMPARE(aliasEvents[0].title, QStringLiteral("Custom Alias"));

        // Windows TZID: 11:00 EDT == 15:00 UTC.
        const auto winEvents = Calendar::parseIcs(ics, utc(2026, 3, 9, 14, 59), berlin);
        QCOMPARE(winEvents.size(), 1);
        QCOMPARE(winEvents[0].title, QStringLiteral("Windows TZ"));

        // Floating Berlin: 17:00 CET == 16:00 UTC.
        const auto floatEvents = Calendar::parseIcs(ics, utc(2026, 3, 9, 15, 59), berlin);
        QCOMPARE(floatEvents.size(), 1);
        QCOMPARE(floatEvents[0].title, QStringLiteral("Floating Berlin"));

        // Gap and fold must fail closed.
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 3, 8, 7, 29), berlin).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 3, 8, 6, 29), berlin).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 11, 1, 5, 29), berlin).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 11, 1, 6, 29), berlin).isEmpty());
    }

    void recurrenceExdateOverridesAndFailClosed() {
        const QByteArray ics =
            "BEGIN:VCALENDAR\r\n"
            "VERSION:2.0\r\n"
            // Weekly MWF with EXDATE and RECURRENCE-ID reschedule + cancellation, starting years ago (fast-forward test)
            "BEGIN:VEVENT\r\n"
            "UID:series-1@example.com\r\n"
            "DTSTART:20200106T150000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=WEEKLY;BYDAY=MO,WE,FR\r\n"
            "EXDATE:20261221T150000Z\r\n"
            "SUMMARY:Core Sync\r\n"
            "LOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            // Override: reschedule Wed Dec 23 from 15:00 to 16:00
            "BEGIN:VEVENT\r\n"
            "UID:series-1@example.com\r\n"
            "RECURRENCE-ID:20261223T150000Z\r\n"
            "DTSTART:20261223T160000Z\r\n"
            "DURATION:PT30M\r\n"
            "SUMMARY:Core Sync (Moved)\r\n"
            "LOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            // Override: cancel Fri Dec 25 (without DTSTART, as some CalDAV servers emit)
            "BEGIN:VEVENT\r\n"
            "UID:series-1@example.com\r\n"
            "RECURRENCE-ID:20261225T150000Z\r\n"
            "STATUS:CANCELLED\r\n"
            "END:VEVENT\r\n"
            // Monthly last Friday (2026-12-25 is last Fri of Dec 2026, 2027-01-29 is last Fri of Jan 2027)
            "BEGIN:VEVENT\r\n"
            "UID:monthly-last-fri@example.com\r\n"
            "DTSTART:20260130T180000Z\r\n"
            "DURATION:PT1H\r\n"
            "RRULE:FREQ=MONTHLY;BYDAY=-1FR\r\n"
            "SUMMARY:Monthly Demo\r\n"
            "LOCATION:https://zoom.us/j/999888\r\n"
            "END:VEVENT\r\n"
            // Monthly last day of month (Feb 28 2026, Apr 30 2026)
            "BEGIN:VEVENT\r\n"
            "UID:monthly-eom@example.com\r\n"
            "DTSTART:20260131T200000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=MONTHLY;BYMONTHDAY=-1\r\n"
            "SUMMARY:Month End\r\n"
            "LOCATION:https://zoom.us/j/777888\r\n"
            "END:VEVENT\r\n"
            // Bi-weekly with WKST=SU vs WKST=MO: DTSTART Mon 2026-12-07; WKST=SU fires Sun 2026-12-20
            "BEGIN:VEVENT\r\n"
            "UID:wkst-su@example.com\r\n"
            "DTSTART:20261207T190000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=WEEKLY;INTERVAL=2;WKST=SU;BYDAY=SU,MO;UNTIL=20261221T190000Z\r\n"
            "SUMMARY:WKST Sunday\r\n"
            "LOCATION:https://zoom.us/j/222333\r\n"
            "END:VEVENT\r\n"
            // Yearly BYMONTH + ordinal BYDAY (4th Thursday of Nov 2026 is 2026-11-26)
            "BEGIN:VEVENT\r\n"
            "UID:yearly-nov@example.com\r\n"
            "DTSTART:20251127T170000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=YEARLY;BYMONTH=11;BYDAY=4TH\r\n"
            "SUMMARY:Annual Checkin\r\n"
            "LOCATION:https://zoom.us/j/666777\r\n"
            "END:VEVENT\r\n"
            // RDATE extra occurrence
            "BEGIN:VEVENT\r\n"
            "UID:rdate-ok@example.com\r\n"
            "DTSTART:20261220T080000Z\r\n"
            "DURATION:PT30M\r\n"
            "RDATE:20261224T080000Z\r\n"
            "SUMMARY:Ad-hoc Sync\r\n"
            "LOCATION:https://zoom.us/j/888999\r\n"
            "END:VEVENT\r\n"
            // Unsupported YEARLY BYDAY without BYMONTH -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:bad-yearly@example.com\r\n"
            "DTSTART:20260101T070000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=YEARLY;BYDAY=10MO\r\n"
            "SUMMARY:Bad Yearly\r\n"
            "LOCATION:https://zoom.us/j/123123\r\n"
            "END:VEVENT\r\n"
            // Unsupported COUNT + UNTIL -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:bad-both@example.com\r\n"
            "DTSTART:20261223T060000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=DAILY;COUNT=2;UNTIL=20261225T060000Z\r\n"
            "SUMMARY:Bad Both\r\n"
            "LOCATION:https://zoom.us/j/123124\r\n"
            "END:VEVENT\r\n"
            // Daily with COUNT=2
            "BEGIN:VEVENT\r\n"
            "UID:daily-count@example.com\r\n"
            "DTSTART:20261222T100000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=DAILY;COUNT=2\r\n"
            "SUMMARY:Two Day Sprint\r\n"
            "LOCATION:https://zoom.us/j/111222\r\n"
            "END:VEVENT\r\n"
            // Unsupported RRULE (BYSETPOS) -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:bad-bysetpos@example.com\r\n"
            "DTSTART:20261223T120000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=-1\r\n"
            "SUMMARY:Unsupported\r\n"
            "LOCATION:https://zoom.us/j/333444\r\n"
            "END:VEVENT\r\n"
            // Unsupported RRULE (HOURLY) -> fail closed
            "BEGIN:VEVENT\r\n"
            "UID:bad-hourly@example.com\r\n"
            "DTSTART:20261223T130000Z\r\n"
            "DURATION:PT15M\r\n"
            "RRULE:FREQ=HOURLY\r\n"
            "SUMMARY:Hourly\r\n"
            "LOCATION:https://zoom.us/j/444555\r\n"
            "END:VEVENT\r\n"
            // RANGE=THISANDFUTURE -> taints entire UID, fail closed
            "BEGIN:VEVENT\r\n"
            "UID:tainted@example.com\r\n"
            "DTSTART:20261216T140000Z\r\n"
            "DURATION:PT30M\r\n"
            "RRULE:FREQ=WEEKLY\r\n"
            "SUMMARY:Tainted\r\n"
            "LOCATION:https://zoom.us/j/555666\r\n"
            "END:VEVENT\r\n"
            "BEGIN:VEVENT\r\n"
            "UID:tainted@example.com\r\n"
            "RECURRENCE-ID;RANGE=THISANDFUTURE:20261223T140000Z\r\n"
            "DTSTART:20261223T140000Z\r\n"
            "DURATION:PT30M\r\n"
            "SUMMARY:Tainted Override\r\n"
            "LOCATION:https://zoom.us/j/555666\r\n"
            "END:VEVENT\r\n"
            // All-day event -> ignored
            "BEGIN:VEVENT\r\n"
            "UID:allday@example.com\r\n"
            "DTSTART;VALUE=DATE:20261223\r\n"
            "DTEND;VALUE=DATE:20261224\r\n"
            "SUMMARY:Holiday\r\n"
            "LOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\n"
            "END:VCALENDAR\r\n";

        // EXDATE Mon Dec 21 15:00 excluded
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 21, 14, 59)).isEmpty());
        // Original Wed Dec 23 15:00 suppressed by reschedule override
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 23, 14, 59)).isEmpty());
        // Moved Wed Dec 23 16:00 fires
        const auto moved = Calendar::parseIcs(ics, utc(2026, 12, 23, 15, 59));
        QCOMPARE(moved.size(), 1);
        QCOMPARE(moved[0].title, QStringLiteral("Core Sync (Moved)"));
        // Cancelled Fri Dec 25 15:00 suppressed
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 25, 14, 59)).isEmpty());
        // Following Mon Dec 28 15:00 still fires!
        const auto nextMon = Calendar::parseIcs(ics, utc(2026, 12, 28, 14, 59));
        QCOMPARE(nextMon.size(), 1);
        QCOMPARE(nextMon[0].title, QStringLiteral("Core Sync"));

        // Monthly -1FR on 2027-01-29 18:00
        const auto monthly = Calendar::parseIcs(ics, utc(2027, 1, 29, 17, 59));
        QCOMPARE(monthly.size(), 1);
        QCOMPARE(monthly[0].title, QStringLiteral("Monthly Demo"));

        // Monthly BYMONTHDAY=-1 hits Feb 28 2026 and Apr 30 2026
        const auto febEnd = Calendar::parseIcs(ics, utc(2026, 2, 28, 19, 59));
        QCOMPARE(febEnd.size(), 1);
        QCOMPARE(febEnd[0].title, QStringLiteral("Month End"));
        const auto aprEnd = Calendar::parseIcs(ics, utc(2026, 4, 30, 19, 59));
        QCOMPARE(aprEnd.size(), 1);
        QCOMPARE(aprEnd[0].title, QStringLiteral("Month End"));

        // WKST=SU bi-weekly fires Sun Dec 20 & Mon Dec 21 (UNTIL boundary), NOT Sun Jan 3
        QCOMPARE(Calendar::parseIcs(ics, utc(2026, 12, 20, 18, 59)).size(), 1);
        QCOMPARE(Calendar::parseIcs(ics, utc(2026, 12, 21, 18, 59)).size(), 1);
        QVERIFY(Calendar::parseIcs(ics, utc(2027, 1, 3, 18, 59)).isEmpty());

        // Yearly BYMONTH=11;BYDAY=4TH hits 2026-11-26 17:00
        const auto yearly = Calendar::parseIcs(ics, utc(2026, 11, 26, 16, 59));
        QCOMPARE(yearly.size(), 1);
        QCOMPARE(yearly[0].title, QStringLiteral("Annual Checkin"));

        // RDATE hits 2026-12-24 08:00
        const auto rdate = Calendar::parseIcs(ics, utc(2026, 12, 24, 7, 59));
        QCOMPARE(rdate.size(), 1);
        QCOMPARE(rdate[0].title, QStringLiteral("Ad-hoc Sync"));

        // Daily COUNT=2 fires on Dec 22 & Dec 23, NOT Dec 24
        QCOMPARE(Calendar::parseIcs(ics, utc(2026, 12, 23, 9, 59)).size(), 1);
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 24, 9, 59)).isEmpty());

        // Unsupported BYSETPOS, HOURLY, RANGE=THISANDFUTURE, COUNT+UNTIL, and YEARLY BYDAY without BYMONTH all fail closed
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 23, 11, 59)).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 23, 12, 59)).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 23, 13, 59)).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 12, 23, 5, 59)).isEmpty());
        QVERIFY(Calendar::parseIcs(ics, utc(2026, 3, 9, 6, 59)).isEmpty());
    }

    void pathValidationAndFolderScanning() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString icsFile = dir.filePath(QStringLiteral("work.ics"));
        const QString txtFile = dir.filePath(QStringLiteral("notes.txt"));
        const QString linkFile = dir.filePath(QStringLiteral("link.ics"));
        const QString subDir = dir.filePath(QStringLiteral("sub"));
        const QString hiddenDir = dir.filePath(QStringLiteral(".hidden"));
        QVERIFY(QDir().mkpath(subDir));
        QVERIFY(QDir().mkpath(hiddenDir));
        QVERIFY(writeFile(icsFile, "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n"));
        QVERIFY(writeFile(txtFile, "not a calendar"));
        QVERIFY(writeFile(subDir + QStringLiteral("/team.ics"), "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n"));
        QVERIFY(writeFile(hiddenDir + QStringLiteral("/secret.ics"), "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n"));
        QVERIFY(QFile::link(icsFile, linkFile));

        QVERIFY(Calendar::isValidPath(icsFile));
        QVERIFY(Calendar::isValidPath(dir.path()));
        QVERIFY(!Calendar::isValidPath(txtFile));
        QVERIFY(!Calendar::isValidPath(linkFile));
        QVERIFY(!Calendar::isValidPath(QStringLiteral("relative/work.ics")));
        QVERIFY(!Calendar::isValidPath(QStringLiteral("/")));
        QVERIFY(!Calendar::isValidPath(QDir::homePath()));

        QString problem;
        const QStringList files = Calendar::calendarFiles(dir.path(), &problem);
        QVERIFY(problem.isEmpty());
        QCOMPARE(files.size(), 2);
        QVERIFY(files.contains(icsFile));
        QVERIFY(files.contains(subDir + QStringLiteral("/team.ics")));
    }

    void onlyOpensTheCallWhenAskedAndHidesItInPrivateMode() {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("calendar.ics");
        const auto start = QDateTime::currentDateTimeUtc().addSecs(30).toString("yyyyMMdd'T'HHmmss'Z'").toUtf8();
        QVERIFY(writeFile(path, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:call\r\nDTSTART:" + start +
            "\r\nDURATION:PT30M\r\nSUMMARY:Planning\r\nLOCATION:https://meet.google.com/abc-defg-hij\r\n"
            "END:VEVENT\r\nEND:VCALENDAR\r\n"));
        LinkReceiver links;
        QDesktopServices::setUrlHandler("https", &links, "receive");
        const auto reset = qScopeGuard([] { QDesktopServices::unsetUrlHandler("https"); });
        Settings settings;
        History history(settings);
        Meeting meeting(settings, history);
        Calendar calendar(settings, meeting);
        QVERIFY(settings.save({{"meetingsEnabled", true}, {"calendarPath", path}}));
        QVERIFY(!calendar.active());
        QVERIFY(settings.setValue("calendarReminders", true));
        QCOMPARE(calendar.title(), "Planning");
        QCOMPARE(settings.values()["meetingReminders"], true);
        QVERIFY(settings.setValue("meetingReminders", false));
        QVERIFY(!calendar.active());
        QVERIFY(settings.setValue("meetingReminders", true));
        QCOMPARE(calendar.title(), "Planning");
        QVERIFY(!meeting.active());
        QVERIFY(settings.setValue("privateMode", true));
        QVERIFY(!calendar.active());
        QVERIFY(!calendar.join());
        QVERIFY(links.opened.isEmpty());
        QVERIFY(settings.setValue("privateMode", false));
        QVERIFY(calendar.join());
        QCOMPARE(links.opened, QUrl("https://meet.google.com/abc-defg-hij"));
        QVERIFY(!calendar.active());
        QVERIFY(!meeting.active());
    }
};

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    QTemporaryDir home;
    if (!home.isValid())
        return 1;
    for (auto key : {"HOME", "XDG_DATA_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"})
        qputenv(key, home.path().toUtf8());
    qputenv("PATH", home.filePath(QStringLiteral("bin")).toUtf8());
    qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    qputenv("GIO_USE_VFS", "local");
    qunsetenv("DBUS_SESSION_BUS_ADDRESS");
    QApplication app(argc, argv);
    CalendarTests tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "calendar_test.moc"
