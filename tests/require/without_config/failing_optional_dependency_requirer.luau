local dependent = require("./failing_optional_dependency")
assert(dependent.value == 5)
return true
