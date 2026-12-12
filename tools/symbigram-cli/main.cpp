// Symbigram - a Telegram client for Symbian Anna/Belle.
// Copyright (C) 2026 - GPL-3.0-or-later, see LICENSE.
//
// Desktop harness for the protocol core: the crypto self test, the QR encoder dump, and a
// live session driven by commands from a file - the way the protocol was verified against
// Telegram before the phone build.
//
//   symbigram-cli selftest                 crypto / TL / inflate / BigInt vectors
//   symbigram-cli qr <text> [mask]         the QR matrix as lines of 0/1
//   symbigram-cli srp <password> <params>  the SRP proof for tools/check-srp.py
//   symbigram-cli proxytest <host> <port> <secret-hex> [dc]
//                                          full handshake through an MTProto proxy
//   symbigram-cli run [session.dat]        connect; QR login (qr.png + the tg:// url) if
//                                          needed; then commands from sgm-cmd.txt in cwd:
//       dialogs | more | history <n> [count] | send <n|self> <text> | read <n>
//       find <query> | mute <n> on|off | clear <n> | logout | quit
#include <QSet>
#include "emojitable.h"
#include "emojitext.h"
#include "savepaths.h"
#include "authkeyhandshake.h"
#include "mtprototransport.h"
#include "crypto.h"
#include "bigint.h"
#include "dh.h"
#include "faketls.h"
#include "inflate.h"
#include "qrcode.h"
#include "ogg.h"
#include "opusvoice.h"
#include "secretapi.h"
#include "secretchat.h"
#include "srp.h"
#include "telegramservers.h"
#include "telegramsession.h"
#include "tgapi.h"
#include "tgcredentials.h"
#include "tlconstructors.h"
#include "tlobject.h"
#include "tlreader.h"
#include "tlwriter.h"

#include <opus.h>
#include <math.h>
#include <QVector>

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QStringList>
#include <QTextStream>
#include <QTimer>
#include <cstdio>

static QTextStream out(stdout);

static void say(const QString &s) { out << s << endl; out.flush(); }

// -- self test --------------------------------------------------------------------------------------------

static int failures = 0;

static void check(bool ok, const char *what)
{
    say(QString::fromLatin1(ok ? "  ok    %1" : "  FAIL  %1").arg(QLatin1String(what)));
    if (!ok) ++failures;
}

static QByteArray hex(const char *h) { return QByteArray::fromHex(h); }

static int selfTest()
{
    say(QLatin1String("hashes"));
    check(Crypto::sha1("abc").toHex() == "a9993e364706816aba3e25717850c26c9cd0d89d", "sha1(abc)");
    check(Crypto::sha256("abc").toHex() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256(abc)");
    check(Crypto::sha256(QByteArray()).toHex() == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256('')");
    check(Crypto::sha256(QByteArray(1000, 'a')).toHex() == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3", "sha256(1000 a)");
    check(Crypto::sha512("abc").toHex() == "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "sha512(abc)");
    check(Crypto::sha512(QByteArray(1000, 'a')).toHex() == "67ba5535a46e3f86dbfbed8cbbaf0125c76ed549ff8b0b9e03e0c88cf90fa634fa7b12b47d77b694de488ace8d9a65967dc96df599727d3292a8d9d447709c97", "sha512(1000 a)");
    // RFC 4231 test case 2
    check(Crypto::hmacSha512("Jefe", "what do ya want for nothing?").toHex() == "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737", "hmac-sha512 rfc4231 #2");
    // PBKDF2-HMAC-SHA512("password", "salt", 1, 64) known vector
    check(Crypto::pbkdf2Sha512("password", "salt", 1, 64).toHex() == "867f70cf1ade02cff3752599a3a53dc4af34c7a669815ae5d513554e1c8cf252c02d470a285a0501bad999bfe943c08f050235d7d68b1da55e63f73b60a57fce", "pbkdf2-sha512 (1 iter)");
    check(Crypto::pbkdf2Sha512("password", "salt", 2, 64).toHex() == "e1d9c16aa681708a45f5c7c4e215ceb66e011a2e9f0040713f18aefdb866d53cf76cab2868a39b9f7840edce4fef5a82be67335c77a6068e04112754f27ccf4e", "pbkdf2-sha512 (2 iters)");

    // RFC 4231 cases 1 and 2 for HMAC-SHA256: the FakeTLS proxy handshake is keyed with it, and
    // it was the one primitive in the crypto layer with no vector behind it.
    check(Crypto::hmacSha256(QByteArray(20, char(0x0b)), "Hi There").toHex()
          == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", "hmac-sha256 rfc4231 #1");
    check(Crypto::hmacSha256("Jefe", "what do ya want for nothing?").toHex()
          == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", "hmac-sha256 rfc4231 #2");

    say(QLatin1String("faketls (ee proxy handshake)"));
    {
        // The layout these checks pin down is TDLib's, which is what the proxies are written
        // against: 517 bytes, a record claiming TLS 1.0 of length 0x0200, a client_hello of
        // 0x01fc, and the keyed digest at offset 11. A proxy that disagrees relays us to the
        // real site instead of saying no, so a layout slip would look like a dead proxy.
        const QByteArray key16 = hex("e9a4f23b1d768c04a8d7f39120ca5b6e");
        const int when = 1765000000;
        QByteArray digest;
        const QByteArray hello = FakeTls::clientHello(key16, QLatin1String("biscotti.yektanet.com"), when, &digest);
        check(hello.size() == 517, "clientHello is 517 bytes");
        check(hello.left(5) == hex("1603010200"), "record header 16 03 01 02 00");
        check(hello.mid(5, 4) == hex("010001fc"), "handshake header 01 00 01 fc");
        check(hello.mid(11, 32) == digest, "the digest is written at offset 11");
        check(hello.indexOf(QByteArray("biscotti.yektanet.com")) > 0, "the secret's domain is the SNI");

        // Recompute the way a proxy does: zero the random, HMAC, un-XOR the timestamp.
        QByteArray zeroed = hello;
        for (int i = 0; i < 32; ++i) zeroed[11 + i] = '\0';
        QByteArray mac = Crypto::hmacSha256(key16, zeroed);
        check(mac.left(28) == digest.left(28), "the proxy recomputes the same first 28 bytes");
        int stamp = 0;
        for (int i = 3; i >= 0; --i)
            stamp = (stamp << 8) | (uchar(mac.at(28 + i)) ^ uchar(digest.at(28 + i)));
        check(stamp == when, "the timestamp comes back out of bytes 28..32");

        // A reply the way a proxy sends it: ServerHello record, ChangeCipherSpec, filler.
        QByteArray body = hex("0200007603035a") + QByteArray(110, 'S');
        QByteArray reply = hex("160303") + QByteArray(1, char((body.size() >> 8) & 0xff))
                         + QByteArray(1, char(body.size() & 0xff)) + body
                         + hex("140303000101") + hex("170303") + hex("0010") + QByteArray(16, 'F');
        for (int i = 0; i < 32; ++i) reply[11 + i] = '\0';
        const QByteArray theirs = Crypto::hmacSha256(key16, digest + reply);
        for (int i = 0; i < 32; ++i) reply[11 + i] = theirs.at(i);
        check(FakeTls::serverHelloLength(reply) == reply.size(), "serverHelloLength spans the whole reply");
        check(FakeTls::serverHelloLength(reply.left(reply.size() - 1)) == 0, "a short reply is 'still arriving'");
        check(FakeTls::serverHelloLength(hex("170303000141")) == -1, "a non-handshake reply is rejected");
        check(FakeTls::verifyServerHello(key16, digest, reply), "verifyServerHello accepts the real reply");
        QByteArray tampered = reply;
        tampered[11] = char(uchar(tampered.at(11)) ^ 0x01);
        check(!FakeTls::verifyServerHello(key16, digest, tampered), "verifyServerHello rejects a flipped bit");
        check(!FakeTls::verifyServerHello(hex("00000000000000000000000000000000"), digest, reply),
              "verifyServerHello rejects the wrong secret");

        // Records out, records in. 3000 bytes must split, because TDLib cuts at 2878.
        const QByteArray payload = QByteArray(3000, 'p');
        const QByteArray wrapped = FakeTls::wrap(payload, true);
        check(wrapped.left(6) == hex("140303000101"), "the first record is preceded by ChangeCipherSpec");
        check(wrapped.mid(6, 3) == hex("170303"), "payload travels as application data");
        check(wrapped.size() == 6 + 5 + 2878 + 5 + 122, "3000 bytes split at 2878");
        check(FakeTls::wrap(payload, false).size() == 5 + 2878 + 5 + 122, "no ChangeCipherSpec after the first");

        FakeTls::RecordReader reader;
        QByteArray got;
        bool ok = true;
        for (int off = 0; off < wrapped.size(); off += 97)
            ok = ok && reader.feed(wrapped.mid(off, 97), &got);
        check(ok && got == payload, "RecordReader reassembles records split across reads");
        // Telling apart the ways a connection can fail to be a proxy. The phone log that drove
        // this showed an OpenSSH banner where the proxy should have been - the hostname had
        // moved - and the app blamed the secret and the clock for it.
        check(FakeTls::classify(QByteArray("SSH-2.0-OpenSSH_9.6p1 Ubuntu")) == FakeTls::ReplySsh,
              "an SSH banner is recognised as an SSH server");
        check(FakeTls::classify(hex("1503030002022f")) == FakeTls::ReplyAlert,
              "a fatal TLS alert is the proxy refusing us");
        check(FakeTls::classify(hex("160303007a020000")) == FakeTls::ReplyHandshake,
              "a ServerHello record is a TLS handshake");
        check(FakeTls::classify(hex("48545450")) == FakeTls::ReplyNotTls,
              "an HTTP reply is not TLS");
        check(FakeTls::classify(hex("1603")) == FakeTls::ReplyIncomplete,
              "two bytes are not enough to judge");

        // The hello carries two GREASE extension types, drawn from only sixteen values. They
        // must never land on the same one: that is the same extension twice, a malformed hello,
        // and the proxy answers by relaying us to the real site rather than saying no. Parse the
        // extension list out of a few hundred hellos and insist the types are always distinct.
        int dupes = 0, parsed = 0;
        for (int t = 0; t < 400; ++t) {
            QByteArray d;
            const QByteArray h = FakeTls::clientHello(key16, QLatin1String("sony.com"), when + t, &d);
            int pos = 43;                                   // past record, handshake header, version, random
            if (pos >= h.size()) break;
            pos += 1 + uchar(h.at(pos));                    // legacy_session_id
            if (pos + 2 > h.size()) break;
            pos += 2 + ((uchar(h.at(pos)) << 8) | uchar(h.at(pos + 1)));   // cipher suites
            if (pos >= h.size()) break;
            pos += 1 + uchar(h.at(pos));                    // compression methods
            if (pos + 2 > h.size()) break;
            const int extEnd = pos + 2 + ((uchar(h.at(pos)) << 8) | uchar(h.at(pos + 1)));
            pos += 2;
            QSet<int> seen;
            bool dup = false;
            while (pos + 4 <= extEnd && pos + 4 <= h.size()) {
                const int type = (uchar(h.at(pos)) << 8) | uchar(h.at(pos + 1));
                const int len = (uchar(h.at(pos + 2)) << 8) | uchar(h.at(pos + 3));
                if (seen.contains(type)) dup = true;
                seen.insert(type);
                pos += 4 + len;
            }
            ++parsed;
            if (pos != extEnd) dup = true;                  // the list did not add up
            if (dup) ++dupes;
        }
        check(parsed == 400, "400 hellos parse as a well-formed extension list");
        check(dupes == 0, "no hello ever repeats an extension type (the GREASE collision)");

        FakeTls::RecordReader bad;
        QByteArray sink;
        check(!bad.feed(hex("990303000101") + QByteArray(1, 'x'), &sink), "RecordReader rejects a junk record type");
    }

    say(QLatin1String("aes"));
    QByteArray key = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    QByteArray pt = hex("00112233445566778899aabbccddeeff");
    QByteArray ct = Crypto::aesEncryptBlock(key, pt);
    check(ct.toHex() == "8ea2b7ca516745bfeafc49904b496089", "aes-256 fips-197 encrypt");
    check(Crypto::aesDecryptBlock(key, ct) == pt, "aes-256 fips-197 decrypt");
    // IGE with the FIPS key, zero plaintext; reference from pycryptodome AES-ECB chained by hand
    QByteArray igeKey = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    QByteArray igeIv = hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    QByteArray igePlain(32, '\0');
    QByteArray igeCt = Crypto::aesIgeEncrypt(igePlain, igeKey, igeIv);
    check(igeCt.toHex() == "4a7f16441cee6781e8374f261edeb88dc77147ebd5121de8d0fae7762423b6bf", "aes-256 ige encrypt");
    check(Crypto::aesIgeDecrypt(igeCt, igeKey, igeIv) == igePlain, "aes-256 ige decrypt");
    QByteArray big = Crypto::randomBytes(4096);
    check(Crypto::aesIgeDecrypt(Crypto::aesIgeEncrypt(big, igeKey, igeIv), igeKey, igeIv) == big, "aes ige round trip 4 KB");

    say(QLatin1String("bigint"));
    BigInt a = BigInt::fromBytesBE(hex("0123456789abcdef0123456789abcdef0123456789abcdef"));
    BigInt b = BigInt::fromBytesBE(hex("fedcba9876543210fedcba98"));
    check(BigInt::mul(a, b).toBytesBE().toHex() == "0121fa00ad77d742247acc913fca99aad180b8793fca99aad05ebe789252c268ad05ebe8", "mul");
    BigInt q, r;
    BigInt::divMod(a, b, q, r);
    check(q.toBytesBE().toHex() == "01249249249249237ec687d6" && r.toBytesBE().toHex() == "348a7bdb05b1d774f531aadf", "divmod");
    check(BigInt::modPow(BigInt::fromUInt(4), BigInt::fromUInt(13), BigInt::fromUInt(497)).toBytesBE().toHex() == "01bd", "modpow small");   // 4^13 mod 497 = 445
    // 2^(p-1) mod p == 1 for a prime p (Fermat) with the Telegram prime
    BigInt prime = BigInt::fromBytesBE(hex(
        "c71caeb9c6b1c9048e6c522f70f13f73980d40238e3e21c14934d037563d930f48198a0aa7c14058229493d22530f4dbfa336f6e0ac925139543aed44cce7c37"
        "20fd51f69458705ac68cd4fe6b6b13abdc9746512969328454f18faf8c595f642477fe96bb2a941d5bcd1d4ac8cc49880708fa9b378e3c4f3a9060bee67cf9a4"
        "a4a695811051907e162753b56b0f6b410dba74d8a84b2a14b3144e0ef1284754fd17ed950d5965b4b9dd46582db1178d169c6bc465b0d6ff9ca3928fef5b9ae4"
        "e418fc15e83ebea0f87fa9ff5eed70050ded2849f47bf959d956850ce929851f0d8115f635b105ee2e4e15d04b2454bf6f4fadf034b10403119cd8e3b92fcc5b"));
    BigInt pMinus1 = BigInt::sub(prime, BigInt::one());
    QTime t;
    t.start();
    BigInt fermat = BigInt::modPow(BigInt::fromUInt(2), pMinus1, prime);
    int modpowMs = t.elapsed();
    check(BigInt::compare(fermat, BigInt::one()) == 0, "2^(p-1) mod p == 1 (2048-bit modpow)");
    say(QString::fromLatin1("  2048-bit modpow: %1 ms").arg(modpowMs));
    t.start();
    bool prime2 = DhValidation::isProbablePrime(BigInt::fromUInt(1000003)) && !DhValidation::isProbablePrime(BigInt::fromUInt(1000001));
    check(prime2, "miller-rabin small");
    check(BigInt::fromBytesBE(hex("00000001")).toBytesBE(4).toHex() == "00000001" && BigInt::fromUInt(0x1234).toBytesBE().toHex() == "1234", "byte conversions");

    say(QLatin1String("pq"));
    quint64 p1, q1;
    PqFactorization::factor(Q_UINT64_C(1724114033281923457), p1, q1);
    check(p1 == Q_UINT64_C(1229739323) && q1 == Q_UINT64_C(1402015859), "factor 1724114033281923457");
    PqFactorization::factor(Q_UINT64_C(2986732942540444289), p1, q1);
    check(p1 == Q_UINT64_C(1621103371) && q1 == Q_UINT64_C(1842407459), "factor 2986732942540444289");

    say(QLatin1String("rsa keys"));
    QList<RsaKey> keys = TelegramServers::publicKeys();
    check(keys.size() == 4 && quint64(keys.at(0).fingerprint()) == Q_UINT64_C(0xc3b42b026ce86b21)
          && quint64(keys.at(1).fingerprint()) == Q_UINT64_C(0x9a996a1db11c729b)
          && quint64(keys.at(2).fingerprint()) == Q_UINT64_C(0xb05b2a6f70cdea78)
          && quint64(keys.at(3).fingerprint()) == Q_UINT64_C(0x71e025b6c76033e3), "fingerprints derived from the PEMs");

    say(QLatin1String("tl"));
    TlWriter w;
    w.writeInt(-2).writeLong(Q_INT64_C(0x1122334455667788)).writeBytes("hello").writeBytes(QByteArray(300, 'x')).writeString(QString::fromUtf8("\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82")).writeBool(true).writeDouble(1.5);
    TlReader rd(w.toByteArray());
    bool tlOk = rd.readInt() == -2 && rd.readLong() == Q_INT64_C(0x1122334455667788) && rd.readBytes() == "hello"
             && rd.readBytes() == QByteArray(300, 'x') && rd.readString() == QString::fromUtf8("\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82") && rd.readBool() && rd.readDouble() == 1.5 && rd.atEnd();
    check(tlOk, "writer/reader round trip with padding");
    check(w.length() % 4 == 0, "4-byte alignment");
    // schema walk: nearestDc#8e1a1775 country:string this_dc:int nearest_dc:int
    TlWriter nd;
    nd.writeConstructor(Tl::NearestDc).writeString(QLatin1String("NL")).writeInt(2).writeInt(4);
    TlReader ndr(nd.toByteArray());
    TlObject o = TlSchema::readObject(ndr);
    check(o.ctor() == Tl::NearestDc && o.str("country") == QLatin1String("NL") && o.intOr("this_dc") == 2 && o.intOr("nearest_dc") == 4, "schema-driven read");
    // conditional fields: auth.loginToken#629f1980 expires:int token:bytes, inside a
    // message#7600b9d3 walk we test flags via updateShortMessage
    TlWriter usm;
    usm.writeConstructor(Tl::UpdateShortMessage).writeInt(2).writeInt(77).writeLong(12345).writeString(QLatin1String("hi")).writeInt(10).writeInt(1).writeInt(1700000000);
    TlReader usmr(usm.toByteArray());
    TlObject u = TlSchema::readObject(usmr);
    TgMessage m = TgApi::readShortMessage(u, 999);
    check(m.out && m.id == 77 && m.peer.id == 12345 && m.fromId == 999 && m.text == QLatin1String("hi") && !u.has("fwd_from"), "flags and absent fields");
    check(TlSchema::isKnown(Tl::Message) && TlSchema::isKnown(Tl::Updates) && !TlSchema::isKnown(0x12345678), "schema table lookups");

    // -- a channel post's comments --
    // messageReplies says two different things under one name: on a channel post with comments
    // open, flags.0 is set and channel_id names the discussion group; on an ordinary group
    // message it is a bare reply count with no group and so nothing to link to. Only the first
    // kind earns the link, and getting that wrong either hides the thread or offers a link that
    // leads nowhere, so both shapes are pinned here.
    {
        // messageReplies#83d60fc2 flags replies replies_pts [recent_repliers] [channel_id] ...
        TlWriter rep;
        rep.writeConstructor(Tl::MessageReplies).writeInt(1)    // flags.0: comments + channel_id
           .writeInt(7).writeInt(0).writeLong(Q_INT64_C(555));
        TlWriter bare;
        bare.writeConstructor(Tl::MessageReplies).writeInt(0).writeInt(3).writeInt(0);

        // message#7600b9d3 flags flags2 id [from_id] peer_id ... date message ... replies(0.23)
        TlWriter peer;
        peer.writeConstructor(Tl::PeerChannel).writeLong(Q_INT64_C(100));

        TlWriter post;
        post.writeConstructor(Tl::Message).writeInt(1 << 23).writeInt(0).writeInt(42)
            .writeRaw(peer.toByteArray()).writeInt(1700000000).writeString(QLatin1String("post"))
            .writeRaw(rep.toByteArray());
        TlReader pr(post.toByteArray());
        TgMessage pm = TgApi::readMessage(TlSchema::readObject(pr));
        check(pm.hasComments() && pm.commentCount == 7 && pm.commentGroupId == Q_INT64_C(555),
              "a post with comments names the discussion group");

        TlWriter grp;
        grp.writeConstructor(Tl::Message).writeInt(1 << 23).writeInt(0).writeInt(43)
           .writeRaw(peer.toByteArray()).writeInt(1700000000).writeString(QLatin1String("msg"))
           .writeRaw(bare.toByteArray());
        TlReader gr(grp.toByteArray());
        TgMessage gm = TgApi::readMessage(TlSchema::readObject(gr));
        check(!gm.hasComments() && gm.commentCount == -1,
              "a reply count with no discussion group is not a comments link");

        TlWriter plain;
        plain.writeConstructor(Tl::Message).writeInt(0).writeInt(0).writeInt(44)
             .writeRaw(peer.toByteArray()).writeInt(1700000000).writeString(QLatin1String("plain"));
        TlReader plr(plain.toByteArray());
        TgMessage plm = TgApi::readMessage(TlSchema::readObject(plr));
        check(!plm.hasComments() && plm.commentCount == -1, "a post without replies offers nothing");

        // messages.discussionMessage#a6341782 flags messages ... unread_count chats users.
        // The root message's OWN peer is the discussion group - the channel never appears in it -
        // which is the whole reason this round trip to the server exists.
        TlWriter root;      // messageEmpty#90a6ca84 flags id [peer_id] is enough: id and peer only
        root.writeConstructor(Tl::MessageEmpty).writeInt(1).writeInt(9001)
            .writeConstructor(Tl::PeerChannel).writeLong(Q_INT64_C(555));
        TlWriter dm;
        dm.writeConstructor(Tl::MessagesDiscussionMessage).writeInt(0)
          .writeConstructor(Tl::Vector).writeInt(1).writeRaw(root.toByteArray())
          .writeInt(0)                                       // unread_count
          .writeConstructor(Tl::Vector).writeInt(0)          // chats
          .writeConstructor(Tl::Vector).writeInt(0);         // users
        TlReader dmr(dm.toByteArray());
        TgPeer group;
        int rootId = 0;
        const bool found = TgApi::readDiscussionMessage(TlSchema::readObject(dmr), &group, &rootId);
        check(found && group.kind == TgPeer::Channel && group.id == Q_INT64_C(555) && rootId == 9001,
              "the thread root names the group to open and the id to page from");

        TlWriter empty;
        empty.writeConstructor(Tl::MessagesDiscussionMessage).writeInt(0)
             .writeConstructor(Tl::Vector).writeInt(0).writeInt(0)
             .writeConstructor(Tl::Vector).writeInt(0)
             .writeConstructor(Tl::Vector).writeInt(0);
        TlReader er(empty.toByteArray());
        TgPeer noGroup;
        int noRoot = 7;
        check(!TgApi::readDiscussionMessage(TlSchema::readObject(er), &noGroup, &noRoot),
              "a thread the server did not send is not opened");
    }

    say(QLatin1String("inflate"));
    // gzip of "hello hello hello hello" made with python gzip (mtime 0)
    QByteArray gz = hex("1f8b08000000000002ffcb48cdc9c957c8402701e3513d8d17000000");
    bool gzOk = false;
    try { gzOk = Inflate::gunzip(gz) == "hello hello hello hello"; } catch (const TlException &e) { say(QLatin1String("    ") + e.message()); }
    check(gzOk, "gunzip fixed/dynamic block");
    QFile big2(QLatin1String("selftest.gz"));
    if (big2.open(QIODevice::ReadOnly)) {
        QByteArray data = big2.readAll();
        bool ok = false;
        try { ok = Crypto::sha256(Inflate::gunzip(data)).toHex() == "47a3ea647081fe831890e43b24fa567bb90cffe3ae8755b75b9edebfc32f0e9b"; } catch (const TlException &e) { say(QLatin1String("    ") + e.message()); }
        check(ok, "gunzip selftest.gz (126 KB, dynamic blocks)");
    }

    say(QLatin1String("qr"));
    QVector<bool> modules;
    int size = 0;
    check(QrCode::encode(QLatin1String("tg://login?token=AQIDBAUGBwgJCgsMDQ4PEBESExQVFhcYGRobHB0eHyA"), modules, size) && size == 33, "encode login url (version 4)");


    say(QLatin1String("secret chats"));
    {
        // The Telegram built-in 2048-bit safe prime, g = 3. Simulate both ends of a secret
        // chat locally: creator A and participant B exchange keys and messages.
        QByteArray p = hex(
            "c71caeb9c6b1c9048e6c522f70f13f73980d40238e3e21c14934d037563d930f48198a0aa7c14058229493d22530f4dbfa336f6e0ac925139543aed44cce7c37"
            "20fd51f69458705ac68cd4fe6b6b13abdc9746512969328454f18faf8c595f642477fe96bb2a941d5bcd1d4ac8cc49880708fa9b378e3c4f3a9060bee67cf9a4"
            "a4a695811051907e162753b56b0f6b410dba74d8a84b2a14b3144e0ef1284754fd17ed950d5965b4b9dd46582db1178d169c6bc465b0d6ff9ca3928fef5b9ae4"
            "e418fc15e83ebea0f87fa9ff5eed70050ded2849f47bf959d956850ce929851f0d8115f635b105ee2e4e15d04b2454bf6f4fadf034b10403119cd8e3b92fcc5b");
        int g = 3;
        SecretChat a, b;
        QByteArray gA = a.startAsCreator(2000, 42, g, p);
        QByteArray gB = b.acceptAsParticipant(7, 99, 1000, 2000, gA, g, p);
        bool ok = a.finishAsCreator(7, 99, 1000, 2000, gB, b.keyFingerprint());
        check(ok && a.keyFingerprint() == b.keyFingerprint(), "DH key exchange agrees on the key");

        // A (creator) sends; B decrypts. The creator out_seq_no is odd, so the first one is 1.
        int seq = -1;
        QByteArray enc = a.encryptMessage(SecretApi::textMessage(11, 0, QString::fromUtf8("hello secret \xd0\xbc\xd0\xb8\xd1\x80")));
        SecretContent c1 = SecretApi::read(b.decryptMessage(enc, seq));
        check(c1.kind == SecretContent::Text && c1.text == QString::fromUtf8("hello secret \xd0\xbc\xd0\xb8\xd1\x80") && seq == 1, "creator -> participant text, out_seq 1");

        // B (participant) replies; A decrypts. The participant out_seq_no is even, so first is 0.
        QByteArray enc2 = b.encryptMessage(SecretApi::textMessage(12, 0, QLatin1String("reply back")));
        SecretContent c2 = SecretApi::read(a.decryptMessage(enc2, seq));
        check(c2.kind == SecretContent::Text && c2.text == QLatin1String("reply back") && seq == 0, "participant -> creator text, out_seq 0");

        // A second creator message advances the odd out_seq to 3.
        QByteArray enc3 = a.encryptMessage(SecretApi::textMessage(13, 0, QLatin1String("second")));
        SecretContent c3 = SecretApi::read(b.decryptMessage(enc3, seq));
        check(c3.text == QLatin1String("second") && seq == 3, "creator second message, out_seq 3");

        // A tampered ciphertext must be rejected.
        QByteArray bad = enc3;
        bad[bad.size() - 1] = bad.at(bad.size() - 1) ^ 0x01;
        bool rejected = false;
        try { int s2; b.decryptMessage(bad, s2); } catch (const TlException &) { rejected = true; }
        check(rejected, "tampered secret message rejected");

        // A service action round-trips.
        SecretContent c4 = SecretApi::read(SecretApi::read(SecretApi::notifyLayer(1, 73)).kind == SecretContent::NotifyLayer
                                           ? SecretApi::notifyLayer(1, 73) : QByteArray());
        check(SecretApi::read(SecretApi::notifyLayer(1, 73)).kind == SecretContent::NotifyLayer
              && SecretApi::read(SecretApi::notifyLayer(1, 73)).layer == 73, "notifyLayer service message");
        Q_UNUSED(c4);
    }

    say(QLatin1String("opus voice"));
    {
        int err = 0;
        OpusEncoder *enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
        check(enc && err == OPUS_OK, "create opus encoder");
        int lookahead = 0;
        if (enc) opus_encoder_ctl(enc, OPUS_GET_LOOKAHEAD(&lookahead));

        OggWriter w(12345);
        QByteArray head("OpusHead");
        head.append(char(1)).append(char(1));                                 // version 1, 1 channel
        head.append(char(lookahead & 0xff)).append(char((lookahead >> 8) & 0xff));
        head.append(char(0x80)).append(char(0xbb)).append(char(0)).append(char(0)); // input rate 48000
        head.append(char(0)).append(char(0)).append(char(0));                 // output gain 0, mapping family 0
        w.addPacket(head, 0, true, false);
        QByteArray tags("OpusTags");
        tags.append(char(4)).append(char(0)).append(char(0)).append(char(0)).append("Symb"); // vendor
        tags.append(char(0)).append(char(0)).append(char(0)).append(char(0));                 // 0 comments
        w.addPacket(tags, 0, true, false);

        const int frame = 960;   // 20 ms at 48 kHz
        const int nframes = 50;  // ~1 second
        qint64 granule = 0;
        QVector<opus_int16> pcmIn(frame);
        unsigned char pkt[4000];
        for (int f = 0; f < nframes; ++f) {
            for (int i = 0; i < frame; ++i) {
                double t = double(f * frame + i) / 48000.0;
                pcmIn[i] = opus_int16(8000.0 * sin(2.0 * 3.14159265358979 * 440.0 * t));
            }
            int nb = enc ? opus_encode(enc, pcmIn.data(), frame, pkt, sizeof(pkt)) : -1;
            granule += frame;
            if (nb > 0) w.addPacket(QByteArray(reinterpret_cast<char *>(pkt), nb), granule, false, f == nframes - 1);
        }
        if (enc) opus_encoder_destroy(enc);
        QByteArray ogg = w.result();
        check(ogg.size() > 200 && ogg.startsWith("OggS"), "muxed an ogg/opus stream");

        QString e;
        OpusVoice::Pcm pcm = OpusVoice::decode(ogg, 48000, &e);
        check(pcm.channels == 1 && pcm.sampleRate == 48000 && pcm.frames() > 40000, "decoded ~1s of voice pcm");
        qint64 energy = 0;
        const opus_int16 *sp = reinterpret_cast<const opus_int16 *>(pcm.data.constData());
        for (int i = 0; i < pcm.frames(); ++i) energy += qAbs(int(sp[i]));
        check(pcm.frames() > 0 && energy / (pcm.frames() ? pcm.frames() : 1) > 1000, "decoded tone has audible amplitude");

        OpusVoice::Pcm pcm16 = OpusVoice::decode(ogg, 16000, 0);
        check(pcm16.sampleRate == 16000 && pcm16.frames() > 13000, "decoded at 16 kHz");

        // Encode PCM ourselves (the record path), then decode it back.
        QByteArray raw;
        for (int i = 0; i < 16000; ++i) {            // 1 s of 16 kHz mono tone
            qint16 v = qint16(6000.0 * sin(2.0 * 3.14159265358979 * 330.0 * i / 16000.0));
            raw.append(char(v & 0xff)).append(char((v >> 8) & 0xff));
        }
        OpusVoice::Encoded en = OpusVoice::encode(raw, 16000, 1, 0);
        check(!en.isEmpty() && en.ogg.startsWith("OggS") && en.durationMs > 900 && en.durationMs < 1100, "encoded 1s of pcm to ogg/opus");
        check(en.waveform.size() == (100 * 5 + 7) / 8, "waveform is 100 packed 5-bit samples");
        OpusVoice::Pcm back = OpusVoice::decode(en.ogg, 16000, 0);
        qint64 en2 = 0;
        const qint16 *bp = reinterpret_cast<const qint16 *>(back.data.constData());
        for (int i = 0; i < back.frames(); ++i) en2 += qAbs(int(bp[i]));
        check(back.frames() > 13000 && back.frames() ? (en2 / back.frames() > 800) : false, "round-trip encode->decode keeps the tone");
    }

    say(QLatin1String("peer cache eviction"));
    {
        // The cache absorbs every sender the server mentions, so in a busy supergroup it is the
        // one structure that grows without end. These checks pin down the two things that make
        // bounding it safe: what must never be evicted, and the fact that what IS evicted is
        // always the oldest - so the chat currently on screen, whose senders were absorbed most
        // recently, keeps its names.
        TgPeerCache c;
        const int cap = TgPeerCache::KTransientLimit;

        QSet<QString> keep;                       // five "dialogs"
        for (int i = 1; i <= 5; ++i) keep.insert(TgPeer(TgPeer::User, i).key());
        c.protectOnly(keep);

        TgPeerInfo one;
        for (int i = 1; i <= 5; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, i, 777);
            one.title = QString::fromLatin1("dialog %1").arg(i);
            c.put(one);
        }
        // One contact, well before the flood, recognised by its flag rather than by the set.
        one = TgPeerInfo();
        one.peer = TgPeer(TgPeer::User, 6, 777);
        one.title = QLatin1String("a contact");
        one.isContact = true;
        c.put(one);

        // Now scroll past three times the cap in strangers.
        const int strangers = cap * 3;
        for (int i = 0; i < strangers; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 1000 + i, 777);
            one.title = QString::fromLatin1("stranger %1").arg(i);
            c.put(one);
        }

        check(c.transientCount() <= cap, "the eviction queue stays within the cap");
        check(c.count() <= cap + 8, "the cache stays within the cap plus the protected few");
        for (int i = 1; i <= 5; ++i)
            if (c.title(TgPeer(TgPeer::User, i)) != QString::fromLatin1("dialog %1").arg(i)) {
                check(false, "a protected dialog peer survived the flood");
                break;
            }
        check(c.title(TgPeer(TgPeer::User, 5)) == QLatin1String("dialog 5"), "protected dialog peers survive");
        check(c.title(TgPeer(TgPeer::User, 6)) == QLatin1String("a contact"), "a contact survives even though it is not in the protected set");
        check(c.withHash(TgPeer(TgPeer::User, 3)).accessHash == 777, "a protected peer keeps its access hash");

        // Newest kept, oldest dropped: this is what protects the open chat.
        check(c.contains(TgPeer(TgPeer::User, 1000 + strangers - 1)), "the newest stranger is still cached");
        check(!c.contains(TgPeer(TgPeer::User, 1000)), "the oldest stranger was evicted");

        // Re-absorbing a peer already present must not queue it a second time, or the queue
        // would outgrow the cache it exists to bound.
        const int before = c.transientCount();
        for (int i = 0; i < 50; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 1000 + strangers - 1 - i, 777);
            one.title = QLatin1String("seen again");
            c.put(one);
        }
        check(c.transientCount() == before, "re-absorbing a cached peer does not re-queue it");
        check(c.title(TgPeer(TgPeer::User, 1000 + strangers - 1)) == QLatin1String("seen again"), "re-absorbing still updates the entry");

        // A stranger that later becomes a dialog stops being evictable.
        keep.insert(TgPeer(TgPeer::User, 1000 + strangers - 1).key());
        c.protectOnly(keep);
        for (int i = 0; i < cap * 2; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 500000 + i, 777);
            one.title = QLatin1String("later stranger");
            c.put(one);
        }
        check(c.title(TgPeer(TgPeer::User, 1000 + strangers - 1)) == QLatin1String("seen again"),
              "a peer promoted to protected is no longer evicted");

        for (int i = 0; i < cap * 2; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 900000 + i, 777);
            one.title = QLatin1String("final stranger");
            c.put(one);
        }
        check(c.count() <= cap + 8, "the cap holds across repeated floods");
    }
    {
        // A peer DEMOTED from protected - a chat left, a channel deleted - has to become
        // evictable rather than lingering forever in a third state. Checked on a cache well
        // below the cap, because protectOnly trims as it goes and a full queue cannot grow.
        TgPeerCache c;
        QSet<QString> keep;
        for (int i = 1; i <= 3; ++i) keep.insert(TgPeer(TgPeer::User, i).key());
        c.protectOnly(keep);
        TgPeerInfo one;
        for (int i = 1; i <= 3; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, i, 777);
            one.title = QLatin1String("dialog");
            c.put(one);
        }
        for (int i = 0; i < 10; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 2000 + i, 777);
            one.title = QLatin1String("stranger");
            c.put(one);
        }
        check(c.transientCount() == 10 && c.count() == 13, "protected peers stay out of the queue");
        c.protectOnly(QSet<QString>());
        check(c.transientCount() == 13, "peers that lose protection join the eviction queue");

        // And they really do go when the pressure comes.
        const int cap2 = TgPeerCache::KTransientLimit;
        for (int i = 0; i < cap2 * 2; ++i) {
            one = TgPeerInfo();
            one.peer = TgPeer(TgPeer::User, 900000 + i, 777);
            one.title = QLatin1String("flood");
            c.put(one);
        }
        check(!c.contains(TgPeer(TgPeer::User, 1)), "a demoted peer is eventually evicted");
    }

    say(QLatin1String("emoji"));
    {
        // Built from surrogate pairs rather than written as literals, so this file stays pure
        // ASCII - a double-encoded source string has cost this repository a release before.
        struct U { static QString s(uint cp) {
            QString o;
            if (cp > 0xFFFF) { o += QChar(QChar::highSurrogate(cp)); o += QChar(QChar::lowSurrogate(cp)); }
            else o += QChar(ushort(cp));
            return o;
        } };
        const QString thumb  = U::s(0x1F44D);      // thumbs up - in the basic set
        const QString grin   = U::s(0x1F600);      // grinning  - in the basic set
        const QString abacus = U::s(0x1FAA9);      // no artwork, but named
        const QString flagIL = U::s(0x1F1EE) + U::s(0x1F1F1);
        const QString tone   = U::s(0x1F3FD);      // a skin tone on its own

        check(EmojiText::isEmoji(0x1F44D), "thumbs up is an emoji");
        check(EmojiText::isEmoji(0x203C), "U+203C !! is an emoji (it used to reach the font)");
        check(EmojiText::isEmoji(0x2139), "U+2139 info is an emoji");
        check(EmojiText::isEmoji(0x231B), "U+231B hourglass is an emoji");
        check(EmojiText::isEmoji(0x2935), "U+2935 curving arrow is an emoji");
        check(!EmojiText::isEmoji('a') && !EmojiText::isEmoji(0x0416), "letters are not emoji");
        check(!EmojiText::isEmoji(0x2018), "a typographic quote is not an emoji");

        check(EmojiText::hasArtwork(0x1F44D) && EmojiText::hasArtwork(0x1F600), "the basic set has artwork");
        check(!EmojiText::hasArtwork(0x1FAA9), "an emoji outside the basic set has no artwork");
        check(!EmojiText::hasArtwork(0x1F1EE), "no artwork for a flag, by design");
        check(EmojiText::artworkUrl(0x1F44D) == QLatin1String("qrc:/emoji/e_1f44d.png"), "artwork url");
        // The four-digit padding matters: the generator writes e_00a9.png, not e_a9.png.
        check(EmojiText::artworkUrl(0x00A9).isEmpty() || EmojiText::artworkUrl(0x00A9) == QLatin1String("qrc:/emoji/e_00a9.png"),
              "a low code point pads its filename to four digits");
        check(EmojiText::name(0x1F44D) == QLatin1String("thumbs up"), "named from the table");
        check(!EmojiText::name(0x1FAA9).isEmpty(), "an emoji without artwork still has a name");

        check(EmojiText::isOnlyEmoji(thumb), "a lone emoji is an emoji-only message");
        check(EmojiText::isOnlyEmoji(thumb + QLatin1String("  ") + grin), "emoji and spaces only");
        check(EmojiText::isOnlyEmoji(thumb + U::s(0x1F3FD)), "emoji plus a skin tone is still emoji-only");
        check(!EmojiText::isOnlyEmoji(QLatin1String("hi ") + thumb), "text plus an emoji is not");
        check(!EmojiText::isOnlyEmoji(QLatin1String("")), "empty text is not an emoji-only message");
        check(!EmojiText::isOnlyEmoji(QLatin1String("   ")), "whitespace alone is not");
        check(!EmojiText::isOnlyEmoji(tone), "a skin tone on its own is not a message");

        check(EmojiText::toNames(thumb) == QLatin1String("[thumbs up]"), "named in words");
        check(EmojiText::toNames(thumb + U::s(0x1F3FD)) == QLatin1String("[thumbs up]"),
              "a skin tone is folded away, not named");
        check(EmojiText::toNames(thumb + QLatin1String(" ") + thumb) == QLatin1String("[thumbs up] [thumbs up]"),
              "whitespace between emoji is kept");
        // A flag is named generically on purpose - WHICH flag is what this client never says -
        // and the pair of regional indicators reads as one word, not two.
        check(EmojiText::toNames(flagIL) == QLatin1String("[flag]"), "a flag is one generic [flag]");
        check(EmojiText::toNames(flagIL + flagIL) == QLatin1String("[flag][flag]"), "two flags, two words");
        check(EmojiText::toNames(QLatin1String("ok ") + thumb) == QLatin1String("ok [thumbs up]"),
              "ordinary text survives naming");
        check(!EmojiText::toNames(abacus).isEmpty() && EmojiText::toNames(abacus).startsWith(QLatin1Char('[')),
              "an emoji without artwork is still named");

        // The table has to be sorted, or the binary search silently misses entries.
        bool sorted = true;
        for (int i = 1; i < EmojiTable::KCount; ++i)
            if (EmojiTable::KEntries[i].cp <= EmojiTable::KEntries[i - 1].cp) { sorted = false; break; }
        check(sorted, "the generated table is strictly sorted by code point");
        // Every code point with artwork must also be recognised as an emoji, or it would be
        // handed to the font and drawn as a box while its PNG sat unused in the resources.
        bool allKnown = true;
        int withArt = 0;
        for (int i = 0; i < EmojiTable::KCount; ++i) {
            if (!EmojiTable::KEntries[i].art) continue;
            ++withArt;
            if (!EmojiText::isEmoji(EmojiTable::KEntries[i].cp)) { allKnown = false; break; }
        }
        check(allKnown, "every emoji with artwork is recognised by isEmoji");
        check(withArt > 100, "the basic set actually got generated");

        // -- composing: shortcode out, real emoji back in --
        check(EmojiText::shortcodeFor(0x1F44D) == QLatin1String(":thumbs_up:"), "shortcode for thumbs up");
        check(EmojiText::shortcodeFor(0x1FAA9).isEmpty(), "no shortcode without artwork to show");
        check(EmojiText::fromShortcodes(QLatin1String(":thumbs_up:")) == thumb, "shortcode becomes the emoji");
        check(EmojiText::fromShortcodes(QLatin1String("hi :thumbs_up: there"))
              == QLatin1String("hi ") + thumb + QLatin1String(" there"), "shortcode mid-sentence");
        check(EmojiText::fromShortcodes(QLatin1String(":thumbs_up::thumbs_up:")) == thumb + thumb,
              "two shortcodes back to back");

        // Text that merely contains colons must come through untouched - this is the risk the
        // shortcode scheme carries, so it is pinned down rather than hoped for.
        const char *untouched[] = {
            "10:30", "see you at 10:30:00", "http://example.com:8080/a",
            ":", "::", ":::", ":nope:", ":not_an_emoji:", "a:b:c",
            "ratio 3:1", "", "no colons here at all"
        };
        bool clean = true;
        for (int i = 0; i < 12; ++i) {
            const QString in = QString::fromLatin1(untouched[i]);
            if (EmojiText::fromShortcodes(in) != in) { clean = false; say(QString::fromLatin1("  changed: %1").arg(in)); }
        }
        check(clean, "ordinary text containing colons is left alone");

        // A time written with a real emoji after it must not have the emoji eaten by the colons.
        check(EmojiText::fromShortcodes(QLatin1String("at 10:30 :thumbs_up:"))
              == QLatin1String("at 10:30 ") + thumb, "a colon before a shortcode does not swallow it");

        // Every emoji the picker offers must survive the trip it is going to make: artwork ->
        // shortcode -> back to exactly the same code point. A name that collided or that held a
        // character the parser mishandles would show up here and nowhere else.
        int trips = 0;
        bool allTrip = true;
        for (int i = 0; i < EmojiTable::KCount && allTrip; ++i) {
            const EmojiTable::Entry &e = EmojiTable::KEntries[i];
            if (!e.art) continue;
            const QString code = EmojiText::shortcodeFor(e.cp);
            if (code.isEmpty()) { allTrip = false; break; }
            QString want;
            if (e.cp > 0xFFFF) { want += QChar(QChar::highSurrogate(e.cp)); want += QChar(QChar::lowSurrogate(e.cp)); }
            else want += QChar(ushort(e.cp));
            if (EmojiText::fromShortcodes(code) != want) {
                allTrip = false;
                say(QString::fromLatin1("  round trip failed for U+%1 (%2)")
                    .arg(e.cp, 0, 16).arg(code));
                break;
            }
            ++trips;
        }
        check(allTrip && trips == withArt, "every offered emoji survives shortcode -> emoji");

        // -- the order the picker offers them in --
        // The picker shows exactly the emoji there is artwork for, reordered so the classic
        // yellow smileys lead. Reordering is where an emoji quietly goes missing or appears
        // twice, so the set is pinned to the artwork set rather than trusted.
        const QList<uint> order = EmojiText::paletteOrder();
        check(order.size() == withArt, "the picker offers every emoji with artwork, no more");

        QSet<uint> seen;
        QSet<uint> arted;
        for (int i = 0; i < EmojiTable::KCount; ++i)
            if (EmojiTable::KEntries[i].art) arted.insert(EmojiTable::KEntries[i].cp);
        bool allDrawable = true;
        for (int i = 0; i < order.size(); ++i) {
            seen.insert(order.at(i));
            if (!EmojiText::hasArtwork(order.at(i))) allDrawable = false;
        }
        check(seen.size() == order.size(), "no emoji is offered twice");
        check(seen == arted, "the offered set is exactly the artwork set");
        check(allDrawable, "every offered emoji has artwork to draw");

        // The first row is what the user sees without scrolling, and the whole point of the
        // reordering is that it holds smileys.
        check(!order.isEmpty() && order.at(0) == 0x1F600, "the grinning face leads the picker");
        bool firstRowFaces = order.size() >= 5;
        for (int i = 0; i < 5 && i < order.size(); ++i)
            if (order.at(i) < 0x1F600 || order.at(i) > 0x1F64A) firstRowFaces = false;
        check(firstRowFaces, "the first row of five is all smileys");

        // Faces before gestures before hearts before the rest, and Unicode order kept inside
        // each band - that is what puts the related faces next to one another.
        int lastBand = -1, lastCp = -1;
        bool banded = true;
        for (int i = 0; i < order.size(); ++i) {
            const uint cp = order.at(i);
            const bool face = (cp >= 0x1F600 && cp <= 0x1F64A)
                           || (cp >= 0x1F910 && cp <= 0x1F9D0 && cp != 0x1F91D);
            const bool heart = (cp >= 0x1F493 && cp <= 0x1F49C) || cp == 0x2764 || cp == 0x1F48B
                            || cp == 0x1F5A4 || cp == 0x1F90D || cp == 0x1F9E1;
            const bool hand = !face && !heart
                           && ((cp >= 0x270A && cp <= 0x270C) || (cp >= 0x1F44A && cp <= 0x1F450)
                               || cp == 0x1F4AA || cp == 0x1F64C || cp == 0x1F64F || cp == 0x1F91D);
            const int band = face ? 0 : (hand ? 1 : (heart ? 2 : 3));
            if (band < lastBand) banded = false;
            if (band == lastBand && int(cp) < lastCp) banded = false;
            lastBand = band;
            lastCp = int(cp);
        }
        check(banded, "faces, then gestures, then hearts, then the rest; sorted within each");

        // Every cell in the grid needs all three fields filled, or it draws blank or sends
        // nothing when tapped.
        bool cellsOk = true;
        for (int i = 0; i < order.size(); ++i) {
            const uint cp = order.at(i);
            if (EmojiText::artworkUrl(cp).isEmpty() || EmojiText::shortcodeFor(cp).isEmpty()
                || EmojiText::name(cp).isEmpty())
                cellsOk = false;
        }
        check(cellsOk, "every picker cell has artwork, a shortcode and a name");
    }

    say(QLatin1String("save folders"));
    {
        // Where a saved PHOTO goes when "Saved photos in Gallery" is on. Images sits BESIDE the
        // save folder because the phone's own Images folder is a top-level one; getting this
        // wrong would either bury pictures where the Gallery never looks or nest Images inside
        // Images on a folder the user picked by hand.
        check(SavePaths::galleryDir(QLatin1String("E:/Symbigram")) == QLatin1String("E:/Images/Symbigram"),
              "mass memory: Images beside the save folder");
        check(SavePaths::galleryDir(QLatin1String("F:/Symbigram")) == QLatin1String("F:/Images/Symbigram"),
              "memory card: the same");
        check(SavePaths::galleryDir(QLatin1String("C:/Data/Symbigram")) == QLatin1String("C:/Data/Images/Symbigram"),
              "phone memory: Images under Data, not at the drive root");
        check(SavePaths::galleryDir(QLatin1String("E:/Downloads/Telegram")) == QLatin1String("E:/Downloads/Images/Telegram"),
              "a custom folder keeps its own name");
        // Trailing separators and native slashes both reach this from the settings store.
        check(SavePaths::galleryDir(QLatin1String("E:/Symbigram/")) == QLatin1String("E:/Images/Symbigram"),
              "a trailing slash does not make an empty leaf");
        check(SavePaths::galleryDir(QString::fromLatin1("E:") + QChar(0x5C) + QLatin1String("Symbigram"))
              == QLatin1String("E:/Images/Symbigram"), "native separators are accepted");
        // Already in Images: nest Symbigram, never Images/Images.
        check(SavePaths::galleryDir(QLatin1String("E:/Images")) == QLatin1String("E:/Images/Symbigram"),
              "the Images folder itself gets a subfolder");
        check(SavePaths::galleryDir(QLatin1String("E:/Images/Camera")) == QLatin1String("E:/Images/Camera"),
              "a folder already inside Images is left where it is");
        check(SavePaths::galleryDir(QLatin1String("E:")) == QLatin1String("E:/Images/Symbigram"),
              "a drive root has no parent to sit beside");
        check(SavePaths::galleryDir(QString()).isEmpty(), "no folder, no answer (the caller falls back)");
    }

    say(QLatin1String("post kinds"));
    {
        // The kinds a channel can post that Telegram's own t.me widget refuses to render. Each
        // used to arrive as a bare "attachment" with nothing in the bubble, so these pin down
        // that the constructor is recognised AND that its numbers are read from the right fields.
        TlWriter give;   // messageMediaGiveaway#aa073beb flags channels [countries] [prize_descr] quantity [months] [stars] until_date
        give.writeConstructor(Tl::MessageMediaGiveaway).writeInt(1 << 4)      // flags.4: months
            .writeConstructor(Tl::Vector).writeInt(1).writeLong(Q_INT64_C(777))
            .writeInt(5).writeInt(3).writeInt(1800000000);
        TlReader gr(give.toByteArray());
        check(TgApi::describeMedia(TlSchema::readObject(gr)) == QLatin1String("giveaway: 5 x 3 months of Premium"),
              "a giveaway reads as its prizes");

        TlWriter res;    // messageMediaGiveawayResults#ceaa3ea1
        res.writeConstructor(Tl::MessageMediaGiveawayResults).writeInt(0)
           .writeLong(Q_INT64_C(777)).writeInt(900).writeInt(4).writeInt(1)
           .writeConstructor(Tl::Vector).writeInt(0).writeInt(1800000000);
        TlReader rr(res.toByteArray());
        check(TgApi::describeMedia(TlSchema::readObject(rr)) == QLatin1String("giveaway results: 4 winners, 1 unclaimed"),
              "giveaway results read as winners");

        TlWriter paid;   // messageMediaPaidMedia#a8852491 stars_amount extended_media
        paid.writeConstructor(Tl::MessageMediaPaidMedia).writeLong(Q_INT64_C(50))
            .writeConstructor(Tl::Vector).writeInt(0);
        TlReader pr2(paid.toByteArray());
        check(TgApi::describeMedia(TlSchema::readObject(pr2)) == QLatin1String("paid post: 50 stars"),
              "a paid post names its price");

        // messageMediaToDo#8a53b014 flags todo:TodoList [completions]
        // todoList#49b92a26 flags title:TextWithEntities list:Vector<TodoItem>
        // todoItem#cba9a52f id:int title:TextWithEntities ; textWithEntities#... text entities
        const quint32 KTextWithEntities = 0x751f3146;   // textWithEntities, as a poll question uses
        const quint32 KTodoItem = 0xcba9a52f;
        TlWriter todo;
        todo.writeConstructor(Tl::MessageMediaToDo).writeInt(1)              // flags.0: completions
            .writeConstructor(Tl::TodoList).writeInt(0)
            .writeConstructor(KTextWithEntities).writeString(QLatin1String("Shopping"))
            .writeConstructor(Tl::Vector).writeInt(0)                        // title entities
            .writeConstructor(Tl::Vector).writeInt(2)                        // two items
            .writeConstructor(KTodoItem).writeInt(1)
            .writeConstructor(KTextWithEntities).writeString(QLatin1String("wine"))
            .writeConstructor(Tl::Vector).writeInt(0)
            .writeConstructor(KTodoItem).writeInt(2)
            .writeConstructor(KTextWithEntities).writeString(QLatin1String("cheese"))
            .writeConstructor(Tl::Vector).writeInt(0)
            .writeConstructor(Tl::Vector).writeInt(0);                       // completions: none
        TlReader tr2(todo.toByteArray());
        const QString todoText = TgApi::describeMedia(TlSchema::readObject(tr2));
        check(todoText == QLatin1String("checklist: Shopping (0 of 2 done)"),
              "a checklist reads as its title and progress");
        if (todoText != QLatin1String("checklist: Shopping (0 of 2 done)")) say(QLatin1String("  got: ") + todoText);

        // The server sends messageMediaUnsupported when the media is newer than the layer we
        // asked for; that is a different story from media this client has no words for, and the
        // two must not share a message.
        TlWriter uns;
        uns.writeConstructor(Tl::MessageMediaUnsupported);
        TlReader ur(uns.toByteArray());
        check(TgApi::describeMedia(TlSchema::readObject(ur))
              == QLatin1String("attachment this version cannot show"), "layer-too-old media says so");
    }

    say(failures ? QString::fromLatin1("%1 FAILURE(S)").arg(failures) : QLatin1String("all passed"));
    return failures ? 1 : 0;
}

static int dumpQr(const QString &text, int mask)
{
    QVector<bool> modules;
    int size = 0;
    if (!QrCode::encode(text, modules, size, mask)) { say(QLatin1String("too long")); return 1; }
    for (int r = 0; r < size; ++r) {
        QString line;
        for (int c = 0; c < size; ++c) line += modules.at(r * size + c) ? QLatin1Char('1') : QLatin1Char('0');
        say(line);
    }
    return 0;
}

static void writeQrPng(const QString &url, const QString &path)
{
    QVector<bool> modules;
    int size = 0;
    if (!QrCode::encode(url, modules, size)) return;
    const int quiet = 4, scale = 6;
    int pixels = (size + 2 * quiet) * scale;
    QImage img(pixels, pixels, QImage::Format_RGB32);
    img.fill(0xffffffff);
    for (int r = 0; r < size; ++r)
        for (int c = 0; c < size; ++c)
            if (modules.at(r * size + c))
                for (int y = 0; y < scale; ++y)
                    for (int x = 0; x < scale; ++x)
                        img.setPixel((c + quiet) * scale + x, (r + quiet) * scale + y, 0xff000000);
    img.save(path);
}

// -- live harness --------------------------------------------------------------------------------------

class Harness : public QObject
{
    Q_OBJECT
public:
    Harness(const QString &sessionFile) : m_session(new TelegramSession(this))
    {
        ClientInfo info;
        info.apiId = TG_API_ID;
        info.apiHash = QLatin1String(TG_API_HASH);
        info.deviceModel = QLatin1String("PC (Symbigram harness)");
        info.systemVersion = QLatin1String("Windows");
        info.appVersion = QLatin1String("Symbigram cli");
        info.systemLangCode = QLatin1String("en");
        info.langCode = QLatin1String("en");
        m_session->setClientInfo(info);
        m_session->setSessionFile(sessionFile);

        connect(m_session, SIGNAL(stateChanged()), this, SLOT(onState()));
        connect(m_session, SIGNAL(disconnected(QString)), this, SLOT(onDisconnected(QString)));
        connect(m_session, SIGNAL(qrChanged()), this, SLOT(onQr()));
        connect(m_session, SIGNAL(passwordNeededChanged()), this, SLOT(onPasswordNeeded()));
        connect(m_session, SIGNAL(loginError(QString)), this, SLOT(onLoginError(QString)));
        connect(m_session, SIGNAL(signedIn()), this, SLOT(onSignedIn()));
        connect(m_session, SIGNAL(signedOut(QString)), this, SLOT(onSignedOut(QString)));
        connect(m_session, SIGNAL(selfChanged()), this, SLOT(onSelf()));
        connect(m_session, SIGNAL(dialogsChanged()), this, SLOT(onDialogs()));
        connect(m_session, SIGNAL(dialogChanged(TgPeer)), this, SLOT(onDialog(TgPeer)));
        connect(m_session, SIGNAL(historyLoaded(TgPeer,QList<TgMessage>,int,bool)), this, SLOT(onHistory(TgPeer,QList<TgMessage>,int,bool)));
        connect(m_session, SIGNAL(historyFailed(TgPeer,QString)), this, SLOT(onHistoryFailed(TgPeer,QString)));
        connect(m_session, SIGNAL(messageReceived(TgMessage)), this, SLOT(onMessage(TgMessage)));
        connect(m_session, SIGNAL(messageEdited(TgMessage)), this, SLOT(onEdited(TgMessage)));
        connect(m_session, SIGNAL(messageSent(TgPeer,qint64,TgMessage)), this, SLOT(onSent(TgPeer,qint64,TgMessage)));
        connect(m_session, SIGNAL(downloadProgress(int,qint64,qint64)), this, SLOT(onDlProgress(int,qint64,qint64)));
        connect(m_session, SIGNAL(downloadFinished(int,QString)), this, SLOT(onDlDone(int,QString)));
        connect(m_session, SIGNAL(downloadFailed(int,QString)), this, SLOT(onDlFailed(int,QString)));
        connect(m_session, SIGNAL(uploadProgress(qint64,qint64,qint64)), this, SLOT(onUpProgress(qint64,qint64,qint64)));
        connect(m_session, SIGNAL(messageFailed(TgPeer,qint64,QString)), this, SLOT(onSendFailed(TgPeer,qint64,QString)));
        connect(m_session, SIGNAL(typing(TgPeer,qint64)), this, SLOT(onTyping(TgPeer,qint64)));
        connect(m_session, SIGNAL(readOutbox(TgPeer,int)), this, SLOT(onReadOutbox(TgPeer,int)));
        connect(m_session, SIGNAL(peerResolved(TgPeer)), this, SLOT(onResolved(TgPeer)));
        connect(m_session, SIGNAL(resolveFailed(QString)), this, SLOT(onResolveFailed(QString)));
        connect(m_session, SIGNAL(secretChatRequested(int,qint64)), this, SLOT(onSecretRequested(int,qint64)));
        connect(m_session, SIGNAL(secretChatReady(int)), this, SLOT(onSecretReady(int)));
        connect(m_session, SIGNAL(secretChatDiscarded(int)), this, SLOT(onSecretDiscarded(int)));
        connect(m_session, SIGNAL(secretMessageReceived(int,qint64,QString,int,bool,int)), this, SLOT(onSecretMessage(int,qint64,QString,int,bool,int)));
        connect(m_session, SIGNAL(secretMessageSent(int,qint64,int)), this, SLOT(onSecretSent(int,qint64,int)));
        connect(m_session, SIGNAL(secretMessageFailed(int,qint64,QString)), this, SLOT(onSecretFailed(int,qint64,QString)));
        connect(m_session, SIGNAL(secretMessageExpired(int,qint64)), this, SLOT(onSecretExpired(int,qint64)));
        connect(m_session, SIGNAL(notice(QString)), this, SLOT(onNotice(QString)));
        connect(m_session, SIGNAL(log(QString)), this, SLOT(onLog(QString)));

        m_cmdTimer = new QTimer(this);
        m_cmdTimer->setInterval(1000);
        connect(m_cmdTimer, SIGNAL(timeout()), this, SLOT(pollCommands()));
        m_cmdTimer->start();
        m_session->connectToServer();
    }

private slots:
    void onState()
    {
        static const char *names[] = { "Disconnected", "Connecting", "LoggingIn", "Syncing", "Online" };
        say(QLatin1String("[state] ") + QLatin1String(names[m_session->state()]));
        if (m_session->state() == TelegramSession::Online) m_session->setOnline(true);
    }
    void onDisconnected(const QString &r) { say(QLatin1String("[disconnected] ") + r + QLatin1String(" - reconnecting in 5 s")); QTimer::singleShot(5000, this, SLOT(reconnect())); }
    void reconnect() { if (m_session->state() == TelegramSession::Disconnected) m_session->connectToServer(); }
    void onQr()
    {
        if (m_session->qrUrl().isEmpty()) return;
        say(QLatin1String("[qr] scan with Telegram (Settings > Devices > Link Desktop Device): ") + m_session->qrUrl());
        say(QString::fromLatin1("[qr] expires in %1 s; written to qr.png").arg(m_session->qrExpires() - QDateTime::currentDateTime().toTime_t()));
        writeQrPng(m_session->qrUrl(), QLatin1String("qr.png"));
    }
    void onPasswordNeeded() { say(QLatin1String("[login] two-step verification: put 'password <pw>' into sgm-cmd.txt (hint: ") + m_session->passwordHint() + QLatin1String(")")); }
    void onLoginError(const QString &e) { say(QLatin1String("[login error] ") + e); }
    void onSignedIn() { say(QLatin1String("[signed in]")); }
    void onSignedOut(const QString &r) { say(QLatin1String("[signed out] ") + r); }
    void onSelf() { say(QString::fromLatin1("[self] %1 (%2)").arg(m_session->selfName()).arg(m_session->selfId())); }
    void onDialogs() { say(QString::fromLatin1("[dialogs] %1 chats%2").arg(m_session->dialogs().size()).arg(m_session->dialogsHaveMore() ? QLatin1String(", more available") : QString())); }
    void onDialog(const TgPeer &p) { const TgDialog d = m_session->dialog(p); say(QString::fromLatin1("[dialog] %1 unread=%2 muted=%3").arg(m_session->peers().title(p)).arg(d.unreadCount).arg(d.isMuted(now()))); }
    void onHistory(const TgPeer &p, const QList<TgMessage> &msgs, int offsetId, bool more)
    {
        say(QString::fromLatin1("[history] %1: %2 messages (offset %3, more=%4)").arg(m_session->peers().title(p)).arg(msgs.size()).arg(offsetId).arg(more));
        m_lastHistory = msgs;
        for (int i = msgs.size() - 1; i >= 0; --i) say(QLatin1String("   ") + format(msgs.at(i)));
    }
    void onHistoryFailed(const TgPeer &p, const QString &e) { say(QLatin1String("[history failed] ") + m_session->peers().title(p) + QLatin1String(": ") + e); }
    void onMessage(const TgMessage &m) { say(QLatin1String("[message] ") + m_session->peers().title(m.peer) + QLatin1String(": ") + format(m)); }
    void onEdited(const TgMessage &m) { say(QLatin1String("[edited] ") + format(m)); }
    void onSent(const TgPeer &p, qint64 rid, const TgMessage &m) { say(QString::fromLatin1("[sent] to %1 random=%2 %3").arg(m_session->peers().title(p)).arg(rid).arg(format(m))); }
    void onDlProgress(int job, qint64 got, qint64 total) { say(QString::fromLatin1("[download %1] %2 / %3").arg(job).arg(got).arg(total)); }
    void onDlDone(int job, const QString &path) { say(QString::fromLatin1("[download %1] done: %2").arg(job).arg(path)); }
    void onDlFailed(int job, const QString &e) { say(QString::fromLatin1("[download %1] failed: %2").arg(job).arg(e)); }
    void onUpProgress(qint64 rid, qint64 sent, qint64 total) { say(QString::fromLatin1("[upload %1] %2 / %3").arg(rid).arg(sent).arg(total)); }
    void onSendFailed(const TgPeer &p, qint64 rid, const QString &e) { say(QString::fromLatin1("[send failed] to %1 random=%2: %3").arg(m_session->peers().title(p)).arg(rid).arg(e)); }
    void onTyping(const TgPeer &p, qint64 user) { say(QString::fromLatin1("[typing] %1 in %2").arg(m_session->peers().userName(user)).arg(m_session->peers().title(p))); }
    void onReadOutbox(const TgPeer &p, int maxId) { say(QString::fromLatin1("[read by peer] %1 up to %2").arg(m_session->peers().title(p)).arg(maxId)); }
    void onResolved(const TgPeer &p) { say(QString::fromLatin1("[resolved] %1 -> %2 (%3)").arg(m_session->peers().title(p)).arg(p.key()).arg(p.accessHash)); }
    void onResolveFailed(const QString &e) { say(QLatin1String("[resolve failed] ") + e); }
    void onSecretRequested(int id, qint64 userId) { say(QString::fromLatin1("[secret] incoming request, chat %1 from user %2 - 'acceptsecret %1' to accept").arg(id).arg(userId)); }
    void onSecretReady(int id) { say(QString::fromLatin1("[secret] chat %1 is ready (key hash %2)").arg(id).arg(QString::fromLatin1(m_session->secretChat(id).keyHash.left(8).toHex()))); }
    void onSecretDiscarded(int id) { say(QString::fromLatin1("[secret] chat %1 discarded").arg(id)); }
    void onSecretMessage(int id, qint64 rid, const QString &text, int date, bool out, int ttl) { Q_UNUSED(ttl); say(QString::fromLatin1("[secret %1] %2 %3: %4").arg(id).arg(QDateTime::fromTime_t(date).toString(QLatin1String("HH:mm:ss"))).arg(out ? QLatin1String("me") : QLatin1String("them")).arg(text)); Q_UNUSED(rid); }
    void onSecretSent(int id, qint64 rid, int date) { say(QString::fromLatin1("[secret %1] sent (random %2, date %3)").arg(id).arg(rid).arg(date)); }
    void onSecretFailed(int id, qint64 rid, const QString &e) { say(QString::fromLatin1("[secret %1] send failed: %2").arg(id).arg(e)); Q_UNUSED(rid); }
    void onSecretExpired(int id, qint64 rid) { say(QString::fromLatin1("[secret %1] message %2 self-destructed").arg(id).arg(rid)); }
    void onNotice(const QString &n) { say(QLatin1String("[notice] ") + n); }
    void onLog(const QString &l) { say(QLatin1String("  . ") + l); }

    void pollCommands()
    {
        QFile f(QLatin1String("sgm-cmd.txt"));
        if (!f.exists() || f.size() == 0) return;
        if (!f.open(QIODevice::ReadWrite)) return;
        QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), QString::SkipEmptyParts);
        f.resize(0);
        f.close();
        for (int i = 0; i < lines.size(); ++i) command(lines.at(i).trimmed());
    }

private:
    static int now() { return int(QDateTime::currentDateTime().toTime_t()); }

    QString format(const TgMessage &m) const
    {
        QString who = m.out ? QLatin1String("me") : m_session->peers().userName(m.fromId);
        QString text = m.text;
        if (!m.note.isEmpty()) text += QLatin1String(" [") + m.note + QLatin1Char(']');
        if (m.media.isValid()) text += QString::fromLatin1(" {media id=%1 dc=%2 size=%3 show=%4 big=%5 %6}").arg(m.media.id).arg(m.media.dcId).arg(m.media.fileSize).arg(m.media.sizeType).arg(m.media.bigSizeType).arg(m.media.fileName);
        if (!m.forwardedFrom.isEmpty()) text += QLatin1String(" (fwd from ") + m.forwardedFrom + QLatin1Char(')');
        if (m.replyToId) text += QString::fromLatin1(" (reply to %1)").arg(m.replyToId);
        return QString::fromLatin1("#%1 %2 %3: %4").arg(m.id).arg(QDateTime::fromTime_t(m.date).toString(QLatin1String("dd.MM HH:mm"))).arg(who).arg(text);
    }

    TgPeer peerAt(const QString &arg) const
    {
        if (arg == QLatin1String("self")) return TgPeer(TgPeer::User, m_session->selfId());
        if (!arg.isEmpty() && arg.at(0).isLetter()) return TgPeer::fromKey(arg);   // a peer key like u123/c123
        int n = arg.toInt();
        if (n < 0 || n >= m_session->dialogs().size()) return TgPeer();
        return m_session->dialogs().at(n).peer;
    }

    void command(const QString &line)
    {
        say(QLatin1String("> ") + line);
        QStringList a = line.split(QLatin1Char(' '), QString::SkipEmptyParts);
        if (a.isEmpty()) return;
        QString cmd = a.at(0);
        if (cmd == QLatin1String("quit")) { m_session->disconnectFromServer(); qApp->quit(); }
        else if (cmd == QLatin1String("dialogs")) {
            const QList<TgDialog> &d = m_session->dialogs();
            for (int i = 0; i < d.size(); ++i) {
                const TgPeerInfo info = m_session->peers().info(d.at(i).peer);
                say(QString::fromLatin1("  %1. %2%3 [%4] unread=%5 top=%6 %7%8").arg(i).arg(info.title).arg(d.at(i).pinned ? QLatin1String(" (pinned)") : QString())
                    .arg(d.at(i).peer.key()).arg(d.at(i).unreadCount).arg(d.at(i).topMessageId)
                    .arg(d.at(i).isMuted(now()) ? QLatin1String("(muted) ") : QString()).arg(d.at(i).lastText.left(60)));
            }
        }
        else if (cmd == QLatin1String("more")) m_session->loadMoreDialogs();
        else if (cmd == QLatin1String("folders")) {
            const QList<TgFolder> &f = m_session->folders();
            say(QString::fromLatin1("[folders] %1 custom folders").arg(f.size()));
            for (int i = 0; i < f.size(); ++i) {
                const TgFolder &fo = f.at(i);
                say(QString::fromLatin1("  id=%1 \"%2\" cats(c%3 nc%4 g%5 b%6 bot%7) exMuted=%8 exRead=%9 exArch=%10 emoji=%11 color=%12")
                    .arg(fo.id).arg(fo.title).arg(fo.contacts).arg(fo.nonContacts).arg(fo.groups).arg(fo.broadcasts).arg(fo.bots)
                    .arg(fo.excludeMuted).arg(fo.excludeRead).arg(fo.excludeArchived).arg(fo.emoticon).arg(fo.hasColor ? fo.color : -1));
                say(QString::fromLatin1("     include=[%1] exclude=[%2] pinned=[%3]")
                    .arg(QStringList(fo.include).join(QLatin1String(","))).arg(QStringList(fo.exclude).join(QLatin1String(",")))
                    .arg(QStringList(fo.pinned).join(QLatin1String(","))));
            }
        }
        else if (cmd == QLatin1String("archive")) {
            const QList<TgDialog> &a = m_session->archivedDialogs();
            say(QString::fromLatin1("[archive] %1 chats%2").arg(a.size()).arg(m_session->archiveHasMore() ? QLatin1String(" (more)") : QString()));
            for (int i = 0; i < a.size(); ++i)
                say(QString::fromLatin1("  %1. %2  unread=%3").arg(i).arg(m_session->peers().title(a.at(i).peer)).arg(a.at(i).unreadCount));
        }
        else if (cmd == QLatin1String("refresh")) m_session->refreshDialogs();
        else if (cmd == QLatin1String("history") && a.size() >= 2) m_session->loadHistory(peerAt(a.at(1)), a.size() >= 4 ? a.at(3).toInt() : 0, a.size() >= 3 ? a.at(2).toInt() : 20);
        else if (cmd == QLatin1String("send") && a.size() >= 3) m_session->sendText(peerAt(a.at(1)), QStringList(a.mid(2)).join(QLatin1String(" ")));
        else if (cmd == QLatin1String("read") && a.size() >= 2) { TgDialog d = m_session->dialog(peerAt(a.at(1))); m_session->markRead(d.peer, d.topMessageId); }
        else if (cmd == QLatin1String("typing") && a.size() >= 2) m_session->setTyping(peerAt(a.at(1)), true);
        else if (cmd == QLatin1String("find") && a.size() >= 2) m_session->resolve(QStringList(a.mid(1)).join(QLatin1String(" ")));
        else if (cmd == QLatin1String("mute") && a.size() >= 3) m_session->setMuted(peerAt(a.at(1)), a.at(2) == QLatin1String("on"));
        else if (cmd == QLatin1String("clear") && a.size() >= 2) m_session->deleteHistory(peerAt(a.at(1)));
        else if (cmd == QLatin1String("password") && a.size() >= 2) m_session->checkPassword(QStringList(a.mid(1)).join(QLatin1String(" ")));
        else if (cmd == QLatin1String("sendcode") && a.size() >= 2) m_session->startPhoneLogin(a.at(1));   // requests a real SMS/app code
        else if (cmd == QLatin1String("signin") && a.size() >= 2) m_session->submitCode(a.at(1));
        else if (cmd == QLatin1String("resendcode")) m_session->resendCode();
        else if (cmd == QLatin1String("codehex") && a.size() >= 2) {
            // Offline: print the TL bytes of auth.sendCode / auth.signIn so the encoding can be verified without a live call.
            say(QLatin1String("sendCode: ") + QString::fromLatin1(TgApi::authSendCode(TgApi::normalisePhone(a.at(1)), 1234, QLatin1String("abc")).toHex()));
            say(QLatin1String("signIn:   ") + QString::fromLatin1(TgApi::authSignIn(TgApi::normalisePhone(a.at(1)), QLatin1String("HASH"), a.value(2, QLatin1String("12345"))).toHex()));
        }
        else if (cmd == QLatin1String("logout")) m_session->logOut();
        else if (cmd == QLatin1String("secret") && a.size() >= 2) { TgPeer p = peerAt(a.at(1)); if (p.kind == TgPeer::User) m_session->requestSecretChat(p); else say(QLatin1String("secret chats need a user; open the dialog first")); }
        else if (cmd == QLatin1String("secrets")) { QList<TgSecretChat> sc = m_session->secretChats(); say(QString::fromLatin1("[secrets] %1").arg(sc.size())); for (int i = 0; i < sc.size(); ++i) say(QString::fromLatin1("  chat %1 user %2 state %3 creator %4 ttl %5").arg(sc.at(i).id).arg(sc.at(i).peerUserId).arg(sc.at(i).state).arg(sc.at(i).isCreator).arg(sc.at(i).ttl)); }
        else if (cmd == QLatin1String("acceptsecret") && a.size() >= 2) m_session->acceptSecretChat(a.at(1).toInt());
        else if (cmd == QLatin1String("secretsend") && a.size() >= 3) m_session->sendSecretText(a.at(1).toInt(), QStringList(a.mid(2)).join(QLatin1String(" ")));
        else if (cmd == QLatin1String("secretttl") && a.size() >= 3) m_session->setSecretTtl(a.at(1).toInt(), a.at(2).toInt());
        else if (cmd == QLatin1String("discardsecret") && a.size() >= 2) m_session->discardSecretChat(a.at(1).toInt());
        else if (cmd == QLatin1String("archivechat") && a.size() >= 2) m_session->archiveChat(peerAt(a.at(1)), true);
        else if (cmd == QLatin1String("unarchivechat") && a.size() >= 2) m_session->archiveChat(peerAt(a.at(1)), false);
        else if (cmd == QLatin1String("deletechat") && a.size() >= 2) m_session->deleteChat(peerAt(a.at(1)), a.value(2) == QLatin1String("all"));
        else if (cmd == QLatin1String("movefolder") && a.size() >= 3) m_session->moveToFolder(peerAt(a.at(1)), a.at(2).toInt(), a.value(3) == QLatin1String("remove"));
        else if (cmd == QLatin1String("setfolder") && a.size() >= 3) m_session->setChatFolder(peerAt(a.at(1)), a.at(2).toInt());   // move to exactly this folder (-1 = none)
        else if (cmd == QLatin1String("del") && a.size() >= 3) m_session->deleteMessages(peerAt(a.at(1)), QList<int>() << a.at(2).toInt(), a.value(3) == QLatin1String("all"));
        else if (cmd == QLatin1String("get") && a.size() >= 2) {
            // get <message id> [size]: downloads the attachment of a message shown by history
            for (int i = 0; i < m_lastHistory.size(); ++i)
                if (m_lastHistory.at(i).id == a.at(1).toInt() && m_lastHistory.at(i).media.isValid()) {
                    const TgMedia &md = m_lastHistory.at(i).media;
                    QString size = a.size() >= 3 ? a.at(2) : (md.kind == TgMedia::Photo ? md.sizeType : QString());
                    QString name = QString::fromLatin1("dl_%1_%2.%3").arg(md.id).arg(size).arg(md.kind == TgMedia::Photo ? QLatin1String("jpg") : QLatin1String("bin"));
                    say(QString::fromLatin1("[download] job %1 -> %2").arg(m_session->downloadFile(md, size, name)).arg(name));
                }
        }
        else if (cmd == QLatin1String("avatar") && a.size() >= 2) {
            TgPeer p = peerAt(a.at(1));
            TgPeerInfo info = m_session->peers().info(p);
            say(QString::fromLatin1("[avatar] photo id %1 dc %2 job %3").arg(info.photoId).arg(info.photoDcId)
                .arg(info.photoId ? m_session->downloadPeerPhoto(p, info.photoId, info.photoDcId, QString::fromLatin1("avatar_%1.jpg").arg(p.id)) : 0));
        }
        else if (cmd == QLatin1String("sendfile") && a.size() >= 3) m_session->sendFile(peerAt(a.at(1)), a.at(2), a.value(3) == QLatin1String("photo"), QStringList(a.mid(4)).join(QLatin1String(" ")));
        else if (cmd == QLatin1String("sendvoice") && a.size() >= 2) {
            int secs = a.value(2, QLatin1String("2")).toInt(); if (secs < 1) secs = 2;
            QByteArray raw;
            for (int i = 0; i < 16000 * secs; ++i) { qint16 v = qint16(7000.0 * sin(2.0 * 3.14159265 * 300.0 * i / 16000.0)); raw.append(char(v & 0xff)).append(char((v >> 8) & 0xff)); }
            OpusVoice::Encoded en = OpusVoice::encode(raw, 16000, 1, 0);
            QFile vf(QLatin1String("voice_test.ogg"));
            if (vf.open(QIODevice::WriteOnly | QIODevice::Truncate)) { vf.write(en.ogg); vf.close(); }
            m_session->sendVoice(peerAt(a.at(1)), QLatin1String("voice_test.ogg"), en.durationMs / 1000, en.waveform);
            say(QString::fromLatin1("[voice] sending %1s (%2 bytes ogg, waveform %3)").arg(secs).arg(en.ogg.size()).arg(en.waveform.size()));
        }
        else if (cmd == QLatin1String("offline")) m_session->setOnline(false);
        else if (cmd == QLatin1String("online")) m_session->setOnline(true);
        else if (cmd == QLatin1String("disconnect")) m_session->disconnectFromServer();
        else if (cmd == QLatin1String("connect")) m_session->connectToServer();
        else say(QLatin1String("unknown command"));
    }

    TelegramSession *m_session;
    QTimer *m_cmdTimer;
    QList<TgMessage> m_lastHistory;
};

// -- proxy probe ------------------------------------------------------------------------------------------
//
// Drives the REAL transport against a real MTProto proxy and runs a full auth-key handshake
// through it, so a proxy fault can be told apart from a bug here without a phone in hand.

class ProxyProbe : public QObject
{
    Q_OBJECT
public:
    ProxyProbe(const QString &host, int port, const QByteArray &secret, int dcId)
        : m_transport(new MtprotoTransport(this)), m_handshake(0)
    {
        connect(m_transport, SIGNAL(connected()), this, SLOT(onConnected()));
        connect(m_transport, SIGNAL(disconnected(QString)), this, SLOT(onGone(QString)));
        say(QString::fromLatin1("proxy %1:%2  secret %3 bytes (%4)  dc %5")
            .arg(host).arg(port).arg(secret.size())
            .arg(secret.isEmpty() ? QLatin1String("none")
                                  : QLatin1String(secret.left(1).toHex().constData()))
            .arg(dcId));
        m_transport->setObfuscation(secret);
        m_transport->connectToHost(host, port, dcId);
        QTimer::singleShot(40000, this, SLOT(onTimeout()));
    }

private slots:
    void onConnected()
    {
        say(QLatin1String("transport up - starting the auth-key handshake"));
        m_handshake = new AuthKeyHandshake(m_transport, this);
        connect(m_transport, SIGNAL(packetReceived(QByteArray)), m_handshake, SLOT(onPacket(QByteArray)));
        connect(m_handshake, SIGNAL(log(QString)), this, SLOT(onLog(QString)));
        connect(m_handshake, SIGNAL(finished(AuthKey)), this, SLOT(onKey(AuthKey)));
        connect(m_handshake, SIGNAL(failed(QString)), this, SLOT(onGone(QString)));
        m_handshake->start();
    }
    void onLog(const QString &line) { say(QLatin1String("  ") + line); }
    void onKey(const AuthKey &key)
    {
        say(QString::fromLatin1("OK - auth key created through the proxy, clock off by %1 s")
            .arg(key.timeOffset));
        QCoreApplication::exit(0);
    }
    void onGone(const QString &why)
    {
        say(QLatin1String("FAILED: ") + why);
        QCoreApplication::exit(1);
    }
    void onTimeout() { say(QLatin1String("FAILED: timed out")); QCoreApplication::exit(1); }

private:
    MtprotoTransport *m_transport;
    AuthKeyHandshake *m_handshake;
};

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    qRegisterMetaType<TlObject>("TlObject");
    qRegisterMetaType<TgPeer>("TgPeer");
    qRegisterMetaType<TgMessage>("TgMessage");
    qRegisterMetaType<QList<TgMessage> >("QList<TgMessage>");
    qRegisterMetaType<AuthKey>("AuthKey");
    QStringList args = app.arguments();
    QString cmd = args.value(1);
    if (cmd == QLatin1String("selftest")) return selfTest();
    if (cmd == QLatin1String("qr")) return dumpQr(args.value(2), args.value(3, QLatin1String("-1")).toInt());
    if (cmd == QLatin1String("run")) {
        Harness h(args.value(2, QLatin1String("session.dat")));
        return app.exec();
    }
    if (cmd == QLatin1String("proxytest")) {
        const QString host = args.value(2);
        const int port = args.value(3).toInt();
        const QByteArray secret = QByteArray::fromHex(args.value(4).toLatin1());
        const int dcId = args.value(5, QLatin1String("2")).toInt();
        if (host.isEmpty() || port <= 0) {
            say(QLatin1String("usage: symbigram-cli proxytest <host> <port> <secret-hex> [dc]"));
            return 2;
        }
        ProxyProbe probe(host, port, secret, dcId);
        return app.exec();
    }
    say(QLatin1String("usage: symbigram-cli selftest | qr <text> [mask] | run [session.dat]\n"
                      "       symbigram-cli proxytest <host> <port> <secret-hex> [dc]"));
    return 2;
}

#include "main.moc"
