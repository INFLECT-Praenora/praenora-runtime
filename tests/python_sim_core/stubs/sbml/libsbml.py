"""A stub of the Python environment's libsbml, with the functions the adapter of the provider
sim-core reads an SBML text with: readSBMLFromString() and, of the document it returns,
getLevel(), getNamespaces() (getLength(), getURI()), getSBMLNamespaces() (getURI()) and
getPackageRequired().

It reads the attributes of the text's first element with the standard library's expat, without
the processing of namespaces: its level, its namespace declarations (xmlns and xmlns:<prefix>, in
the order of the text) and the attributes <prefix>:required. A text that expat cannot read up to
its first element gives a document of level 0 without namespaces, as libSBML gives a document with
errors. Every text it reads is appended to READ.
"""

import xml.parsers.expat

READ = []


class _Namespaces:
    def __init__(self, uris):
        self._uris = list(uris)

    def getLength(self):  # noqa: N802 - libsbml's name
        return len(self._uris)

    def getURI(self, index):  # noqa: N802 - libsbml's name
        return self._uris[index]


class _SBMLNamespaces:
    def __init__(self, uri):
        self._uri = uri

    def getURI(self):  # noqa: N802 - libsbml's name
        return self._uri


class SBMLDocument:
    def __init__(self, attributes):
        self._attributes = dict(attributes)
        self._uris = []
        self._prefixes = {}
        for name, value in self._attributes.items():
            if name == "xmlns":
                self._uris.append(value)
            elif name.startswith("xmlns:"):
                self._uris.append(value)
                self._prefixes[value] = name[len("xmlns:"):]

    def getLevel(self):  # noqa: N802 - libsbml's name
        try:
            return int(self._attributes.get("level", "0"))
        except ValueError:
            return 0

    def getNamespaces(self):  # noqa: N802 - libsbml's name
        return _Namespaces(self._uris)

    def getSBMLNamespaces(self):  # noqa: N802 - libsbml's name
        return _SBMLNamespaces(self._attributes.get("xmlns", ""))

    def getPackageRequired(self, uri):  # noqa: N802 - libsbml's name
        prefix = self._prefixes.get(uri)
        return prefix is not None and self._attributes.get(prefix + ":required") == "true"


class _FirstElement(Exception):
    pass


def readSBMLFromString(text):  # noqa: N802 - libsbml's name
    READ.append(text)
    found = {}

    def start(name, attributes):
        found.update(attributes)
        raise _FirstElement()

    parser = xml.parsers.expat.ParserCreate()
    parser.StartElementHandler = start
    try:
        parser.Parse(text, True)
    except _FirstElement:
        return SBMLDocument(found)
    except xml.parsers.expat.ExpatError:
        pass
    return SBMLDocument({})
