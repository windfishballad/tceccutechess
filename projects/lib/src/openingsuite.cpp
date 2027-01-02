/*
    This file is part of Cute Chess.
    Copyright (C) 2008-2018 Cute Chess authors

    Cute Chess is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    Cute Chess is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Cute Chess.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "openingsuite.h"
#include <QFile>
#include <QTextStream>
#include "pgnstream.h"
#include "epdrecord.h"
#include "mersenne.h"

namespace {

const char liveTag[] = "LiveBook";

} // anonymous namespace

OpeningSuite::OpeningSuite(const QString& fen)
	: m_format(EpdFormat),
	  m_order(SequentialOrder),
	  m_gamesRead(0),
	  m_gameIndex(0),
	  m_startIndex(0),
	  m_fen(fen),
	  m_file(nullptr),
	  m_epdStream(nullptr),
	  m_pgnStream(nullptr),
	  m_live(false),
	  m_resume(false)
{
}

OpeningSuite::OpeningSuite(const QString& fileName,
			   Format format,
			   Order order,
			   int startIndex)
	: m_format(format),
	  m_order(order),
	  m_gamesRead(0),
	  m_gameIndex(0),
	  m_startIndex(startIndex),
	  m_fileName(fileName),
	  m_file(nullptr),
	  m_epdStream(nullptr),
	  m_pgnStream(nullptr),
	  m_live(false),
	  m_resume(false)
{
}

OpeningSuite::~OpeningSuite()
{
	if (m_epdStream != nullptr)
	{
		delete m_epdStream->device();
		delete m_epdStream;
	}
	if (m_pgnStream != nullptr)
	{
		delete m_pgnStream->device();
		delete m_pgnStream;
	}
}

OpeningSuite::Format OpeningSuite::format() const
{
	return m_format;
}

OpeningSuite::Order OpeningSuite::order() const
{
	return m_order;
}

bool OpeningSuite::isNull() const
{
	return m_epdStream == nullptr && m_pgnStream == nullptr;
}

bool OpeningSuite::isLive() const
{
	return m_live;
}

void OpeningSuite::setPickedFile(const QString& fileName, bool resume)
{
	m_pickedFileName = fileName;
	m_resume = resume;
}

bool OpeningSuite::readPicked()
{
	m_picked.clear();
	if (m_pickedFileName.isEmpty() || !QFile::exists(m_pickedFileName))
		return true;
	if (!m_resume)
	{
		if (QFile::remove(m_pickedFileName))
			return true;
		qWarning("Can't remove %s", qUtf8Printable(m_pickedFileName));
		return false;
	}

	QFile file(m_pickedFileName);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
	{
		qWarning("Can't open %s", qUtf8Printable(m_pickedFileName));
		return false;
	}
	PgnStream in(&file);
	PgnGame game;
	while (game.read(in))
		m_picked.append(game);
	return true;
}

PgnGame OpeningSuite::nextLiveGame(int maxPlies)
{
	// The openings of the games before a resume
	if (m_gameIndex < m_picked.size())
		return m_picked.at(m_gameIndex++);

	QStringList names;
	for (const PgnGame& game : qAsConst(m_picked))
		names.append(game.tagValue(liveTag));

	PgnGame game;
	bool found = false;
	QFile file(m_fileName);
	if (file.open(QIODevice::ReadOnly | QIODevice::Text))
	{
		PgnStream in(&file);
		while (!found && game.read(in, maxPlies))
			found = !game.tagValue(liveTag).isEmpty()
				&& !names.contains(game.tagValue(liveTag));
	}
	else
		qWarning("Can't open opening suite %s",
			 qUtf8Printable(m_fileName));

	if (!found)
	{
		if (m_picked.isEmpty())
		{
			qWarning("No opening in the live book %s",
				 qUtf8Printable(m_fileName));
			return PgnGame();
		}
		// No new opening: repeat the one played the longest time ago
		int oldest = names.size();
		for (int i = 0; i < names.size(); i++)
		{
			const int last = names.lastIndexOf(names.at(i));
			if (last < oldest)
			{
				oldest = last;
				game = m_picked.at(i);
			}
		}
		qWarning("No new opening in the live book, %s is repeated",
			 qUtf8Printable(game.tagValue(liveTag)));
	}

	m_picked.append(game);
	m_gameIndex++;
	if (!m_pickedFileName.isEmpty()
	&&  !game.write(m_pickedFileName, PgnGame::Verbose))
		qWarning("Can't write %s", qUtf8Printable(m_pickedFileName));
	return game;
}

bool OpeningSuite::initialize()
{
	if (!m_fen.isEmpty())
		return true;

	m_gamesRead = 0;
	m_gameIndex = 0;
	m_filePositions.clear();

	if (m_epdStream != nullptr)
	{
		delete m_epdStream->device();
		delete m_epdStream;
		m_epdStream = nullptr;
	}
	if (m_pgnStream != nullptr)
	{
		delete m_pgnStream->device();
		delete m_pgnStream;
		m_pgnStream = nullptr;
	}

	m_file = new QFile(m_fileName);
	if (!m_file->open(QIODevice::ReadOnly | QIODevice::Text))
	{
		qWarning("Can't open opening suite %s",
			 qUtf8Printable(m_fileName));
		delete m_file;
		return false;
	}

	if (m_format == PgnFormat)
		m_pgnStream = new PgnStream(m_file);

	m_live = false;
	if (m_format == PgnFormat && m_order == SequentialOrder)
	{
		// The book of a resumed tournament can be empty by now
		PgnGame first;
		m_live = (first.read(*m_pgnStream, 1)
			  && !first.tagValue(liveTag).isEmpty())
			 || (m_resume && !m_pickedFileName.isEmpty()
			     && QFile::exists(m_pickedFileName));
		if (m_live)
			return readPicked();
		m_pgnStream->rewind();
	}

	if (m_order == RandomOrder)
	{
		// Create a shuffled vector of file positions
		for (;;)
		{
			FilePosition pos;
			if (m_format == EpdFormat)
				pos = getEpdPos();
			else if (m_format == PgnFormat)
				pos = getPgnPos();

			if (pos.pos == -1)
				break;

			int i = Mersenne::random() % (m_filePositions.size() + 1);
			if (i == m_filePositions.size())
				m_filePositions.append(pos);
			else
			{
				m_filePositions.append(m_filePositions.at(i));
				m_filePositions[i] = pos;
			}
		}
	}
	else if (m_order == SequentialOrder)
	{
		for (int i = 0; i < m_startIndex; i++)
		{
			FilePosition pos;
			if (m_format == EpdFormat)
				pos = getEpdPos();
			else if (m_format == PgnFormat)
				pos = getPgnPos();

			if (pos.pos == -1)
				break;
		}
	}

	if (m_format == EpdFormat)
	{
		m_file->reset();
		m_epdStream = new QTextStream(m_file);
	}

	return true;
}

PgnGame OpeningSuite::nextGame(int maxPlies)
{
	PgnGame game;

	if (!m_fen.isEmpty())
	{
		Chess::Side side(m_fen.section(' ', 1, 1));
		game.setStartingFenString(side, m_fen);
	}
	if (isNull())
		return game;
	if (m_live)
		return nextLiveGame(maxPlies);

	FilePosition pos = { -1, -1 };
	if (m_order == RandomOrder)
	{
		pos = m_filePositions.at(m_gameIndex++);
		if (m_gameIndex >= m_filePositions.size())
			m_gameIndex = 0;
	}

	bool ok = false;
	if (m_format == EpdFormat)
	{
		if (pos.pos != -1)
		{
			m_epdStream->seek(pos.pos);
			m_epdStream->resetStatus();
		}

		EpdRecord epd;
		ok = epd.parse(*m_epdStream);

		// Rewind the EPD input file
		if (m_order == SequentialOrder
		&&  !ok && m_gamesRead > 0 && m_epdStream->atEnd())
		{
			m_epdStream->seek(0);
			m_epdStream->resetStatus();
			ok = epd.parse(*m_epdStream);
		}

		Chess::Side side(epd.fen().section(' ', 1, 1));
		game.setStartingFenString(side, epd.fen());
	}
	else if (m_format == PgnFormat)
	{
		if (pos.pos != -1)
			m_pgnStream->seek(pos.pos, pos.lineNumber);

		ok = game.read(*m_pgnStream, maxPlies);

		// Rewind the PGN input file
		if (m_order == SequentialOrder
		&&  !ok && m_gamesRead > 0)
		{
			m_pgnStream->rewind();
			ok = game.read(*m_pgnStream, maxPlies);
		}
	}

	if (ok)
		m_gamesRead++;
	return game;
}

OpeningSuite::FilePosition OpeningSuite::getPgnPos()
{
	FilePosition pos = { -1, -1 };
	if (!m_pgnStream->nextGame())
		return pos;

	pos.pos = m_pgnStream->pos();
	pos.lineNumber = m_pgnStream->lineNumber();

	char c;
	bool inTag = false;
	bool inQuotes = false;

	while ((c = m_pgnStream->readChar()) != 0)
	{
		if (!inTag)
		{
			if (c == '[')
				inTag = true;
			else if (!isspace(c))
			{
				m_pgnStream->rewindChar();
				break;
			}

			continue;
		}

		if ((c == ']' && !inQuotes) || c == '\n' || c == '\r')
		{
			inTag = false;
			inQuotes = false;
		}
		else if (c == '\"')
			inQuotes = !inQuotes;
	}

	return pos;
}

OpeningSuite::FilePosition OpeningSuite::getEpdPos()
{
	FilePosition pos = { m_file->pos(), -1 };

	while (m_file->readLine().isEmpty())
	{
		if (m_file->atEnd())
		{
			pos.pos = -1;
			break;
		}
		else
			pos.pos = m_file->pos();
	}

	return pos;
}
