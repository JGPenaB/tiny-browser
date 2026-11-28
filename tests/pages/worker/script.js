// A classic worker for workers.html: imports a helper, then answers each message, using timers and fetch
importScripts('helper.js');
onmessage = function (e) {
  if (e.data === 'fetch') {
    fetch('helper.js').then(function (r) { return r.text(); }).then(function (t) { postMessage('fetched ' + /helperValue/.test(t)); });
  } else if (e.data === 'later') {
    setTimeout(function () { postMessage('timer fired'); }, 10);
  } else if (e.data === 'close') {
    postMessage('closing');
    close();
    postMessage('after close');
  } else {
    postMessage(helperValue + ':' + e.data + ':' + self.location.pathname);
  }
};
