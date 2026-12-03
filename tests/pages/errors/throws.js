// A script that throws as it runs, for tests/pages/errorevents.html
var throwsRan = (window.throwsRan || 0) + 1;
throw new Error('from a script file');
