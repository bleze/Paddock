#pragma once

#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QStringList>

struct PdHfRepo {
	QString id;
	qint64 downloads = 0;
	int likes = 0;
	QString createdAt;
	QString lastModified;
	QString pipeline;
	QStringList tags;
};

struct PdHfFile {
	QString path;
	qint64 size = 0;
};

// What was typed in the search box. Hugging Face only searches repository names, so a version ("UD-Q6_K_XL")
// is taken out and looked up in the repositories' files instead.
struct PdHfQuery {
	QString author; // only when a link or an "author/repository" name was given
	QString text;	// what Hugging Face searches for
	QString quant;	// upper case, empty = any
};

// Files of a repo grouped the way people pick them: one entry per quant, plus
// add-ons (lookup tables, MTP heads, vision projectors).
struct PdHfGroup {
	enum class Kind { Quant, Table, Mtp, Projector, Other };
	Kind kind = Kind::Quant;
	QString name;
	QList<PdHfFile> files;
	qint64 totalBytes = 0;
};

class PdHfClient : public QObject {
	Q_OBJECT
  public:
	explicit PdHfClient(QObject* parent = nullptr);

	void setToken(const QString& token) { m_token = token; }
	// Model cards mix markdown with raw HTML and remote images that a QTextBrowser can't show.
	static QString cleanModelCard(const QString& markdown);
	void search(const QString& query, const QString& author, const QString& sort = QStringLiteral("downloads"));
	void listFiles(const QString& repo);
	void fetchReadme(const QString& repo);

	// words, a version, a file name, "author/repository[:version]" or a huggingface.co link
	static PdHfQuery parseQuery(const QString& typed);
	// how well a quant's name answers the wanted one: 2 = that one ("Q6_K_XL" also finds UD-Q6_K_XL),
	// 1 = starts with it ("Q6" finds Q6_K), 0 = another one
	static int quantMatch(const QString& name, const QString& wanted);
	static QList<PdHfGroup> groupFiles(const QList<PdHfFile>& files);
	static QString kindName(PdHfGroup::Kind k);
	static QUrl resolveUrl(const QString& repo, const QString& path);

  signals:
	void searchDone(const QList<PdHfRepo>& repos, const QString& error);
	void filesDone(const QString& repo, const QList<PdHfFile>& files, const QString& error);
	void readmeDone(const QString& repo, const QString& markdown);

  private:
	QNetworkRequest request(const QUrl& url) const;
	QNetworkAccessManager m_net;
	QString m_token;
};
