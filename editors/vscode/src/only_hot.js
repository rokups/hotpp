// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// The middleware of the language client. The client also sends the ".cpp" documents to the
// server, to get the hotc errors of a ".cpp" script. The other features of a ".cpp" file belong
// to clangd. So each feature request of the client for a document that is not language "hot"
// returns no answer, and the server does not get the request. No dependency on the vscode
// module, so a plain node test can run it.
'use strict';

// The names of the middleware functions of the features of the server.
const FEATURES = [
  'provideCompletionItem',
  'provideHover',
  'provideSignatureHelp',
  'provideDefinition',
  'provideReferences',
  'provideDocumentSymbols',
  'provideDocumentFormattingEdits',
  'provideDocumentRangeFormattingEdits',
  'provideOnTypeFormattingEdits',
  'provideCodeActions',
  'provideRenameEdits',
  'prepareRename',
  'provideDocumentSemanticTokens',
  'provideDocumentSemanticTokensEdits',
  'provideDocumentRangeSemanticTokens',
  'provideDocumentHighlights',
  'provideDeclaration',
  'provideTypeDefinition',
  'provideImplementation',
  'provideFoldingRanges',
  'provideSelectionRanges',
  'provideDocumentLinks',
  'provideCodeLenses',
  'provideInlayHints',
  'provideLinkedEditingRange',
];

// The languages that get the features of the server: "hot" and "rml". A ".rml" document holds
// Hot++ code in its script blocks.
const SERVED_LANGUAGES = new Set(['hot', 'rml']);

// Makes the middleware object. In each function the first argument is the document and the last
// argument is the function "next" that calls the server. "documents" gives the open documents.
function onlyHot(documents = () => []) {
  const middleware = {};
  for (const name of FEATURES) {
    middleware[name] = (...args) => {
      const next = args[args.length - 1];
      const document = args[0];
      if (document && !SERVED_LANGUAGES.has(document.languageId)) return undefined;
      return next(...args.slice(0, -1));
    };
  }
  // The server reads a C++ file from disk. An edit of an unsaved C++ file can damage it, so the
  // rename stops. The server has the editor text of a "hot" or "rml" document.
  const rename = middleware.provideRenameEdits;
  middleware.provideRenameEdits = async (...args) => {
    const edit = await rename(...args);
    if (!edit) return edit;
    // Windows paths have no case: clangd can spell a path in a different case than the editor.
    const key = (uri) => (process.platform === 'win32' ? uri.toString().toLowerCase() : uri.toString());
    const targets = new Set(edit.entries().map(([uri]) => key(uri)));
    const dirty = documents().find(
      (d) => d.isDirty && !SERVED_LANGUAGES.has(d.languageId) && targets.has(key(d.uri)));
    if (dirty) throw new Error(`Save ${dirty.uri.fsPath} and then rename again.`);
    return edit;
  };
  return middleware;
}

// The documents that the client sends to the server: the "hot" documents, the ".rml" files and
// the ".cpp" files.
// A C++ header (".h", ".hpp") is not a script. The C++ tools own it, so the server never gets it.
const DOCUMENT_SELECTOR = [
  { scheme: 'file', language: 'hot' },
  { scheme: 'file', pattern: '**/*.rml' },
  { scheme: 'file', language: 'cpp', pattern: '**/*.cpp' },
];

module.exports = { onlyHot, FEATURES, DOCUMENT_SELECTOR };
