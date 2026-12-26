Don't expect this to be anything impressive. It was a university project done back in 2021, and a code overhaul done recently. Better look at more recent stuff

# Linux-Custom-Shell

Written in C, this project is a custom implementation of a Linux shell. The project also provides a Server / Client implementation where the main shell executable can be used to execute a command and return its output by passing the command as an argument (e.g. **./fp ls**).

## Compiling the files

First and foremost, you should have the readline library installed. To do so, open your Linux terminal and run:

**sudo apt-get install libreadline-dev**

From that point onwards, the project can be compiled using:

**make**

This builds the main shell executable (**fp**), the Server / Client applications, and the custom **cp** and **mv** implementations located in the **bin** folder.

The project source files are located in the **src** directory.

## Functionalities

* The user is free to execute normal Linux commands available on the system.
* File management commands **cp**, **mv**, and **dirname** have custom implementations.
* The **cd** command is implemented as a shell built-in.
* Piping between multiple commands is supported.
* Redirection support is provided for **STDIN** and **STDOUT** using **<**, **>**, and **>>**.
* Piping and redirection can be used together.
* Single quotes, double quotes, escaped spaces, and home-directory (`~/`) expansion are supported.

## Extra features

* Simple command history management.
* Autocompletion support through readline.
* Server / Client command execution support.
* Automated tests are available in the **tests** directory and can be run with:

**make test**
