// A worker for tests/pages/errorevents.html: it posts what its own onerror is given, then lets the error go on to its
// Worker object, or with #handled cancels it
self.onerror = function (message, filename, lineno, colno, error) {
  postMessage([arguments.length, message, filename.replace(/^.*\//, ''), lineno, typeof colno, error instanceof Error && error.message].join());
  return location.hash === '#handled';
};
throw new Error('in a worker');
