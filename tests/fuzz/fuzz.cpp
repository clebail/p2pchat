#include "fuzztargets.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// Recherche guidée par la couverture (cf. DEVELOPMENT.md, « Fuzzing ») :
//   P2P_FUZZ=membre P2P_FUZZ_STATE=<dossier> ./fuzz <corpus> [options de libFuzzer]
// P2P_FUZZ_EXAMPLES=1 : écrit d'abord les exemples dans le corpus
namespace {
QString g_target;
}

extern "C" int LLVMFuzzerInitialize(int *, char ***argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    static int argc = 1;
    static QApplication app(argc, *argv);
    QCoreApplication::setOrganizationName("p2pchat-fuzz");
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &m) {
        if (type == QtFatalMsg) {
            std::fprintf(stderr, "FATAL : %s\n", qPrintable(m));
            std::abort();
        }
    });
    g_target = qEnvironmentVariable("P2P_FUZZ");
    if (!Fuzz::targets().contains(g_target)) {
        std::fprintf(stderr, "P2P_FUZZ : %s\n", qPrintable(Fuzz::targets().join(", ")));
        std::exit(1);
    }
    Fuzz::setStateDir(qEnvironmentVariable("P2P_FUZZ_STATE"));
    if (qEnvironmentVariableIsSet("P2P_FUZZ_EXAMPLES"))
        for (int i = 1; (*argv)[i]; ++i)
            if ((*argv)[i][0] != '-') {
                QDir().mkpath((*argv)[i]);
                for (const QByteArray &e : Fuzz::examples(g_target)) {
                    QFile f(QString::fromLocal8Bit((*argv)[i]) + "/"
                            + QCryptographicHash::hash(e, QCryptographicHash::Sha1).toHex());
                    if (f.open(QIODevice::WriteOnly))
                        f.write(e);
                }
                break;
            }
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    Fuzz::run(g_target, QByteArray(reinterpret_cast<const char *>(data), int(size)));
    // libFuzzer finit par exit() : la conversation doit arrêter ses calculs avant que les objets globaux du moteur des
    // jeux disparaissent (inscrit après leur création, donc exécuté avant leur destruction)
    static const int atExit = std::atexit(Fuzz::cleanup);
    (void)atExit;
    return 0;
}

extern "C" std::size_t LLVMFuzzerMutate(std::uint8_t *data, std::size_t size, std::size_t maxSize);

extern "C" std::size_t LLVMFuzzerCustomMutator(std::uint8_t *data, std::size_t size, std::size_t maxSize,
                                               unsigned int seed)
{
    std::mt19937 random(seed);
    if (random() % 4 == 0)
        return LLVMFuzzerMutate(data, size, maxSize);
    const QByteArray out = Fuzz::mutate(g_target, QByteArray(reinterpret_cast<const char *>(data), int(size)), random);
    if (out.isEmpty() || std::size_t(out.size()) > maxSize)
        return LLVMFuzzerMutate(data, size, maxSize);
    std::memcpy(data, out.constData(), std::size_t(out.size()));
    return std::size_t(out.size());
}
