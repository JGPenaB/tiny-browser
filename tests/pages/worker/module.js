// A module worker for workers.html: imports a module and answers with what it exports
import { twice } from './dep.js';
self.onmessage = function (e) { postMessage(twice(e.data) + ':' + (typeof importScripts)); };
