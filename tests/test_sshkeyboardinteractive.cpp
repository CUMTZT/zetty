#include "core/SshKeyboardInteractive.h"

#include <QtTest>

using namespace zerminal;

class TestSshKeyboardInteractive : public QObject {
    Q_OBJECT

private slots:
    void collectsEveryPromptResponse();
    void acceptsEmptyResponse();
    void cancellationStopsRemainingPrompts();
    void promptCountAndResponseLengthLimits();
    void missingHandlerIsRejected();
};

static SshPromptRequest baseRequest()
{
    SshPromptRequest request;
    request.hopTitle = QStringLiteral("目标主机 · 生产");
    request.host = QStringLiteral("prod.example.com");
    request.port = 2222;
    request.user = QStringLiteral("alice");
    request.vaultKey = QStringLiteral("profile:prod:password");
    return request;
}

void TestSshKeyboardInteractive::collectsEveryPromptResponse()
{
    SshKeyboardInteractiveRound round;
    round.instruction = QStringLiteral("Complete the challenge");
    round.prompts = {
        SshKeyboardInteractivePrompt{QStringLiteral("Password:"), false},
        SshKeyboardInteractivePrompt{QStringLiteral("OTP:"), false},
        SshKeyboardInteractivePrompt{QStringLiteral("Username:"), true},
    };
    QVector<SshPromptRequest> seen;
    const SshKeyboardInteractiveResult result = collectKeyboardInteractiveResponses(
        round, baseRequest(),
        [&seen](const SshPromptRequest &request) {
            seen.append(request);
            SshPromptResponse response;
            response.accepted = true;
            if (request.promptIndex == 0)
                response.secret = QStringLiteral("password");
            else if (request.promptIndex == 1)
                response.secret = QStringLiteral("123456");
            else
                response.secret = QStringLiteral("alice");
            return response;
        });

    QVERIFY(result.accepted);
    QVERIFY(result.error.isEmpty());
    QCOMPARE(result.responses,
             QStringList({QStringLiteral("password"), QStringLiteral("123456"),
                          QStringLiteral("alice")}));
    QCOMPARE(seen.size(), 3);
    for (int i = 0; i < seen.size(); ++i) {
        QCOMPARE(seen.at(i).type, SshPromptRequest::Type::KeyboardInteractive);
        QCOMPARE(seen.at(i).hopTitle, QStringLiteral("目标主机 · 生产"));
        QCOMPARE(seen.at(i).host, QStringLiteral("prod.example.com"));
        QCOMPARE(seen.at(i).port, 2222);
        QCOMPARE(seen.at(i).user, QStringLiteral("alice"));
        QCOMPARE(seen.at(i).vaultKey, QStringLiteral("profile:prod:password"));
        QCOMPARE(seen.at(i).instruction, round.instruction);
        QCOMPARE(seen.at(i).promptIndex, i);
        QCOMPARE(seen.at(i).promptCount, 3);
    }
    QCOMPARE(seen.at(0).promptText, QStringLiteral("Password:"));
    QCOMPARE(seen.at(1).promptText, QStringLiteral("OTP:"));
    QCOMPARE(seen.at(2).promptText, QStringLiteral("Username:"));
    QVERIFY(!seen.at(0).echo);
    QVERIFY(!seen.at(1).echo);
    QVERIFY(seen.at(2).echo);
}

void TestSshKeyboardInteractive::acceptsEmptyResponse()
{
    SshKeyboardInteractiveRound round;
    round.prompts = {SshKeyboardInteractivePrompt{QStringLiteral("Press Enter"), true}};
    const SshKeyboardInteractiveResult result = collectKeyboardInteractiveResponses(
        round, baseRequest(),
        [](const SshPromptRequest &) {
            SshPromptResponse response;
            response.accepted = true;
            return response;
        });
    QVERIFY(result.accepted);
    QCOMPARE(result.responses.size(), 1);
    QVERIFY(result.responses.first().isEmpty());
}

void TestSshKeyboardInteractive::cancellationStopsRemainingPrompts()
{
    SshKeyboardInteractiveRound round;
    round.prompts = {SshKeyboardInteractivePrompt{QStringLiteral("Password:"), false},
                     SshKeyboardInteractivePrompt{QStringLiteral("OTP:"), false}};
    int calls = 0;
    const SshKeyboardInteractiveResult result = collectKeyboardInteractiveResponses(
        round, baseRequest(),
        [&calls](const SshPromptRequest &) {
            ++calls;
            return SshPromptResponse();
        });
    QVERIFY(!result.accepted);
    QVERIFY(!result.error.isEmpty());
    QVERIFY(result.responses.isEmpty());
    QCOMPARE(calls, 1);
}

void TestSshKeyboardInteractive::promptCountAndResponseLengthLimits()
{
    SshKeyboardInteractiveRound tooMany;
    for (int i = 0; i < 9; ++i)
        tooMany.prompts.append(SshKeyboardInteractivePrompt{QStringLiteral("Prompt"), false});
    int calls = 0;
    const SshKeyboardInteractiveResult countResult = collectKeyboardInteractiveResponses(
        tooMany, baseRequest(),
        [&calls](const SshPromptRequest &) {
            ++calls;
            SshPromptResponse response;
            response.accepted = true;
            return response;
        });
    QVERIFY(!countResult.accepted);
    QCOMPARE(calls, 0);

    SshKeyboardInteractiveRound tooLong;
    tooLong.prompts = {SshKeyboardInteractivePrompt{QStringLiteral("OTP:"), false}};
    const SshKeyboardInteractiveResult lengthResult = collectKeyboardInteractiveResponses(
        tooLong, baseRequest(),
        [](const SshPromptRequest &) {
            SshPromptResponse response;
            response.accepted = true;
            response.secret = QStringLiteral("12345");
            return response;
        },
        8, 4);
    QVERIFY(!lengthResult.accepted);
    QVERIFY(lengthResult.error.contains(QStringLiteral("过长")));
}

void TestSshKeyboardInteractive::missingHandlerIsRejected()
{
    SshKeyboardInteractiveRound round;
    round.prompts = {SshKeyboardInteractivePrompt{QStringLiteral("Password:"), false}};
    const SshKeyboardInteractiveResult result =
        collectKeyboardInteractiveResponses(round, baseRequest(), {});
    QVERIFY(!result.accepted);
    QVERIFY(!result.error.isEmpty());
}

QTEST_GUILESS_MAIN(TestSshKeyboardInteractive)
#include "test_sshkeyboardinteractive.moc"
